#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

static int passed;
static int skipped;
static int failed;
static char *rill_bin;
static pid_t server_pid = -1;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("test: out of memory\n", stderr);
        exit(2);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

static char *read_file_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return xstrdup("");
    }
    {
        size_t cap = 4096;
        size_t len = 0;
        char *data = xmalloc(cap);
        size_t n;
        while ((n = fread(data + len, 1, cap - len - 1, f)) > 0) {
            len += n;
            if (len + 1 >= cap) {
                cap *= 2;
                data = realloc(data, cap);
                if (!data) {
                    fputs("test: out of memory\n", stderr);
                    exit(2);
                }
            }
        }
        fclose(f);
        data[len] = '\0';
        return data;
    }
}

static void strip_trailing_newlines(char *s) {
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '\n') {
        s[--len] = '\0';
    }
}

static void write_file_all(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(2);
    }
    fputs(data, f);
    fclose(f);
}

static bool contains(const char *haystack, const char *needle) {
    return strstr(haystack ? haystack : "", needle) != NULL;
}

static bool contains_ci(const char *haystack, const char *needle) {
    size_t n = strlen(needle);
    const char *p;
    if (n == 0) {
        return true;
    }
    for (p = haystack; p && *p; p++) {
        if (strncasecmp(p, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

static size_t count_lines(const char *text) {
    size_t lines = 0;
    size_t i;
    if (!text || !*text) {
        return 0;
    }
    for (i = 0; text[i]; i++) {
        if (text[i] == '\n') {
            lines++;
        }
    }
    if (text[strlen(text) - 1] != '\n') {
        lines++;
    }
    return lines;
}

static void check(bool ok, const char *name) {
    if (ok) {
        passed++;
        printf("ok %3d - %s\n", passed, name);
    } else {
        failed++;
        printf("not ok   - %s\n", name);
    }
}

static void expect_eq(const char *name, const char *expected, const char *actual) {
    if (strcmp(expected, actual) == 0) {
        check(true, name);
    } else {
        failed++;
        printf("not ok   - %s (expected [%s], got [%s])\n", name, expected,
               actual);
    }
}

static void expect_code(const char *name, int actual, int expected) {
    char msg[256];
    if (actual == expected) {
        check(true, name);
    } else {
        failed++;
        snprintf(msg, sizeof(msg), "%s (expected exit %d, got %d)", name,
                 expected, actual);
        printf("not ok   - %s\n", msg);
    }
}

static void expect_contains(const char *name, const char *haystack,
                            const char *needle) {
    if (contains(haystack, needle)) {
        check(true, name);
    } else {
        failed++;
        printf("not ok   - %s (missing [%s])\n", name, needle);
    }
}

static void expect_not_contains(const char *name, const char *haystack,
                                const char *needle) {
    if (!contains(haystack, needle)) {
        check(true, name);
    } else {
        failed++;
        printf("not ok   - %s (unexpected [%s])\n", name, needle);
    }
}

static int run_capture_exe(const char *exe, const char *input,
                           const char *force_color, char *const args[],
                           char **out, char **err, int *exit_code) {
    static const char *in_path = ".test-tmp/stdin.txt";
    static const char *out_path = ".test-tmp/stdout.txt";
    static const char *err_path = ".test-tmp/stderr.txt";
    char *argv[64];
    size_t argc = 0;
    pid_t pid;
    int status = 0;

    write_file_all(in_path, input ? input : "");
    while (args && args[argc] && argc + 2 < sizeof(argv) / sizeof(argv[0])) {
        argv[argc + 1] = args[argc];
        argc++;
    }
    argv[0] = (char *)exe;
    argv[argc + 1] = NULL;

    pid = fork();
    if (pid < 0) {
        perror("fork");
        exit(2);
    }
    if (pid == 0) {
        int in_fd = open(in_path, O_RDONLY);
        int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (in_fd < 0 || out_fd < 0 || err_fd < 0) {
            _exit(126);
        }
        dup2(in_fd, STDIN_FILENO);
        dup2(out_fd, STDOUT_FILENO);
        dup2(err_fd, STDERR_FILENO);
        close(in_fd);
        close(out_fd);
        close(err_fd);
        unsetenv("COLUMNS");
        unsetenv("LINES");
        if (force_color) {
            setenv("RILL_FORCE_COLOR", force_color, 1);
        } else {
            unsetenv("RILL_FORCE_COLOR");
        }
        execv(exe, argv);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        exit(2);
    }
    *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    *out = read_file_all(out_path);
    *err = read_file_all(err_path);
    return 0;
}

static int run_capture(const char *input, const char *force_color,
                       char *const args[], char **out, char **err,
                       int *exit_code) {
    return run_capture_exe(rill_bin, input, force_color, args, out, err,
                           exit_code);
}

static void eval_ok(const char *name, const char *source, const char *expected) {
    char *args[] = {(char *)"eval", (char *)source, NULL};
    char *out;
    char *err;
    int code;
    char label[512];
    run_capture("", NULL, args, &out, &err, &code);
    strip_trailing_newlines(out);
    snprintf(label, sizeof(label), "%s exits 0", name);
    expect_code(label, code, 0);
    snprintf(label, sizeof(label), "%s prints the expected output", name);
    expect_eq(label, expected, out);
    free(out);
    free(err);
}

static void eval_fail_contains(const char *name, const char *source,
                               const char *needle) {
    char *args[] = {(char *)"eval", (char *)source, NULL};
    char *out;
    char *err;
    int code;
    char label[512];
    run_capture("", NULL, args, &out, &err, &code);
    strip_trailing_newlines(out);
    snprintf(label, sizeof(label), "%s exits 1", name);
    expect_code(label, code, 1);
    snprintf(label, sizeof(label), "%s reports the expected Thai error", name);
    expect_contains(label, err, needle);
    free(out);
    free(err);
}

static void eval_fail_exact(const char *name, const char *source,
                            const char *expected_error) {
    char *args[] = {(char *)"eval", (char *)source, NULL};
    char *out;
    char *err;
    int code;
    char label[512];
    run_capture("", NULL, args, &out, &err, &code);
    snprintf(label, sizeof(label), "%s exits 1", name);
    expect_code(label, code, 1);
    snprintf(label, sizeof(label), "%s reports the exact error", name);
    expect_eq(label, expected_error, err);
    free(out);
    free(err);
}

static bool has_forbidden_suffix(const char *name) {
    static const char *const suffixes[] = {
        ".sh", ".bash", ".zsh", ".fish", ".rs", ".py", ".rb", ".pl",
        ".php", ".js", ".mjs", ".cjs", ".ts", ".html", ".htm", ".css",
        ".lua", ".tcl", ".swift", ".m", ".mm", ".command"
    };
    size_t i;
    for (i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
        size_t n = strlen(name);
        size_t m = strlen(suffixes[i]);
        if (n >= m && strcmp(name + n - m, suffixes[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool scan_host_files(const char *dir, int depth) {
    DIR *d;
    struct dirent *entry;
    bool found = false;
    if (depth > 8) {
        return false;
    }
    d = opendir(dir);
    if (!d) {
        return false;
    }
    while ((entry = readdir(d)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0 ||
            strcmp(entry->d_name, ".git") == 0 ||
            strcmp(entry->d_name, ".test-tmp") == 0 ||
            strcmp(entry->d_name, "build") == 0 ||
            strcmp(entry->d_name, "Rill.app") == 0) {
            continue;
        }
        if (has_forbidden_suffix(entry->d_name)) {
            printf("non-C host file detected: %s/%s\n", dir, entry->d_name);
            found = true;
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (scan_host_files(path, depth + 1)) {
                found = true;
            }
        }
    }
    closedir(d);
    return found;
}

static size_t count_files_recursive(const char *dir, int depth) {
    DIR *d;
    struct dirent *entry;
    size_t count = 0;
    if (depth > 12) {
        return 0;
    }
    d = opendir(dir);
    if (!d) {
        return 0;
    }
    while ((entry = readdir(d)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0 ||
            strcmp(entry->d_name, ".git") == 0) {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (lstat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            count += count_files_recursive(path, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            count++;
        }
    }
    closedir(d);
    return count;
}

static void remove_tree(const char *path) {
    DIR *d = opendir(path);
    struct dirent *entry;
    if (d) {
        while ((entry = readdir(d)) != NULL) {
            char child[PATH_MAX];
            struct stat st;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
            if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
                remove_tree(child);
            } else {
                remove(child);
            }
        }
        closedir(d);
    }
    rmdir(path);
}

static void test_repository_and_build(void) {
    char *plist;
    char *app_plist;
    char magic[4] = {0};
    FILE *f;

    puts("== repository layout and macOS bundle ==");
    check(access(rill_bin, X_OK) == 0, "the compiled C binary exists");
    check(access("README.md", F_OK) == 0, "the root README exists");
    check(access("前端语言/README.md", F_OK) == 0,
          "前端语言 has a README");
    check(access("后端语言/README.md", F_OK) == 0,
          "后端语言 has a README");
    check(access("前端语言/浏览器/源代码/tui.c", F_OK) == 0,
          "the browser C source lives under 前端语言");
    check(access("后端语言/解释器/c版/src/main.c", F_OK) == 0,
          "the C interpreter entry source exists");
    check(access("后端语言/解释器/c版/src/backend.c", F_OK) == 0,
          "the C evaluator source exists");
    check(access("后端语言/解释器/c版/src/frontend.c", F_OK) == 0,
          "the C parser source exists");
    check(access("后端语言/解释器/c版/src/http.c", F_OK) == 0,
          "the C HTTP source exists");
    check(access("前端语言/文档/语法规则.md", F_OK) == 0,
          "the detailed grammar reference exists");
    check(access("前端语言/文档/入门教程.md", F_OK) == 0,
          "the beginner tutorial exists");
    check(access("前端语言/浏览器/README.md", F_OK) == 0,
          "the browser usage README exists");
    check(access("前端语言/示例/README.md", F_OK) == 0,
          "the example guide exists");
    check(access("后端语言/文档/架构说明.md", F_OK) == 0,
          "the architecture document exists");
    check(access("后端语言/文档/HTTP接口.md", F_OK) == 0,
          "the HTTP interface document exists");
    check(access("后端语言/文档/交互测试报告.md", F_OK) == 0,
          "the interaction test report exists");
    check(!scan_host_files(".", 0),
          "no .sh/.rs/.py/.js/.html/.css or other host-language files remain");
    check(access("Makefile", F_OK) == 0, "Makefile is the build entry point");
    check(count_files_recursive(".", 0) <= 100,
          "the repository contains at most 100 files");
    check(count_files_recursive("前端语言", 0) <= 100,
          "前端语言 contains at most 100 files");
    check(count_files_recursive("后端语言", 0) <= 100,
          "后端语言 contains at most 100 files");
    check(access("前端语言/浏览器/Rill.app/Contents/Info.plist", F_OK) == 0,
          "Rill.app has a Finder Info.plist");
    check(access("前端语言/浏览器/Rill.app/Contents/MacOS/rill", X_OK) == 0,
          "Rill.app contains an executable");
    f = fopen("前端语言/浏览器/Rill.app/Contents/MacOS/rill", "rb");
    if (f) {
        (void)fread(magic, 1, 4, f);
        fclose(f);
    }
    check((memcmp(magic, "\xCF\xFA\xED\xFE", 4) == 0) ||
              (memcmp(magic, "\xFE\xED\xFA\xCF", 4) == 0),
          "the app bundle executable is a native Mach-O binary");
    plist = read_file_all("前端语言/浏览器/Info.plist");
    app_plist = read_file_all("前端语言/浏览器/Rill.app/Contents/Info.plist");
    expect_contains("Info.plist names the C executable", plist,
                    "<string>rill</string>");
    expect_contains("Info.plist declares the application bundle type", plist,
                    "<string>APPL</string>");
    expect_contains("Info.plist explains the Terminal automation request",
                    plist, "NSAppleEventsUsageDescription");
    expect_contains("the packaged Info.plist includes the Terminal usage text",
                    app_plist, "Rill opens Terminal to run its interactive TUI.");
    expect_contains("the packaged Info.plist includes the bundle version",
                    app_plist, "CFBundleShortVersionString");
    free(plist);
    free(app_plist);
}

static void test_help(void) {
    char *args[] = {(char *)"--help", NULL};
    char *out;
    char *err;
    int code;
    puts("== CLI help ==");
    run_capture("", NULL, args, &out, &err, &code);
    expect_code("--help exits 0", code, 0);
    expect_contains("help documents the TUI", out, "TUI");
    expect_contains("help documents rill ui", out, "rill ui");
    expect_contains("help documents ui --dump", out, "ui --dump");
    expect_contains("help documents rill eval", out, "rill eval");
    expect_contains("help documents rill run", out, "rill run");
    expect_contains("help documents rill serve", out, "rill serve");
    free(out);
    free(err);
    {
        char *app_args[] = {(char *)"--help", NULL};
        run_capture_exe("前端语言/浏览器/Rill.app/Contents/MacOS/rill", "",
                        NULL, app_args, &out, &err, &code);
        expect_code("the bundle executable accepts CLI arguments", code, 0);
        expect_contains("the bundle executable shares the C CLI", out,
                        "rill eval");
        free(out);
        free(err);
    }
}

static void run_example_ok(const char *name, const char *path,
                           const char *expected) {
    char *args[] = {(char *)"run", (char *)path, NULL};
    char *out;
    char *err;
    int code;
    char label[512];
    run_capture("", NULL, args, &out, &err, &code);
    strip_trailing_newlines(out);
    snprintf(label, sizeof(label), "%s example exits 0", name);
    expect_code(label, code, 0);
    snprintf(label, sizeof(label), "%s example prints the documented output",
             name);
    expect_eq(label, expected, out);
    free(out);
    free(err);
}

static void test_language_semantics(void) {
    char source[2048];
    puts("== language semantics ==");
    eval_ok("sum of 1,2,3",
            "สตรีม n = 1, 2, 3\nรวม\nแสดง", "6");
    eval_ok("filter and map",
            "สตรีม n = 1, 2, 3, 4, 5\nกรอง ค่า % 2 == 0\nแปลง ค่า * ค่า\nแสดง",
            "4\n16");
    eval_ok("window builds sliding strips",
            "สตรีม n = 1, 2, 3, 4\nหน้าต่าง 2\nแสดง", "[1, 2]\n[2, 3]\n[3, 4]");
    eval_ok("mean over windows",
            "สตรีม n = 2, 4, 6\nหน้าต่าง 2\nเฉลี่ย\nแสดง", "3\n5");
    eval_ok("count after windowing",
            "สตรีม n = 1, 2, 3, 4, 5\nหน้าต่าง 3\nนับ\nแสดง", "3");
    eval_ok("let binding and collect",
            "กำหนด มาตราส่วน = 2\nสตรีม n = 2, 4, 6\nแปลง ค่า * มาตราส่วน\nรวบรวม\nแสดง",
            "[4, 8, 12]");
    eval_ok("Thai string length and concatenation",
            "สตรีม คำ = \"ริล\", \"สตรีม\"\nแปลง ข้อความ(ความยาว(ค่า)) + \" ตัวอักษร\"\nแสดง",
            "3 ตัวอักษร\n5 ตัวอักษร");
    eval_ok("named streams and from",
            "สตรีม a = 10, 20\nสตรีม b = 1, 2\nจาก a\nแปลง ค่า + 1\nแสดง",
            "11\n21");
    eval_ok("min and max collapse to scalars",
            "สตรีม n = 3, 1, 4, 2\nต่ำสุด\nแสดง\nจาก n\nสูงสุด\nแสดง", "1\n4");
    eval_ok("absolute value",
            "สตรีม n = -3, 4, -1\nแปลง สัมบูรณ์(ค่า)\nแสดง", "3\n4\n1");
    eval_ok("Thai booleans short circuit",
            "กำหนด จริงอยู่ = จริง\nกำหนด ไม่จริง = เท็จ\nสตรีม n = 1, 2\nกรอง จริงอยู่ และ ไม่ ไม่จริง\nแสดง",
            "1\n2");
    eval_ok("optional binder and index",
            "สตรีม n = 10, 20\nแปลง ค่า => ค่า + ดัชนี\nแสดง", "10\n21");
    eval_ok("Thai combining marks stay inside identifiers",
            "สตรีม ข้อมูล = 1, 2\nรวม\nแสดง", "3");
    eval_ok("nullable current stream and from snapshots",
            "สตรีม n = 1, 2\nแปลง ค่า * 2\nจาก n\nแสดง", "1\n2");
    eval_ok("mutable variables",
            "กำหนด x = 1\nเปลี่ยน x = x + 4\nพิมพ์ x", "5");
    eval_ok("if true branch",
            "กำหนด x = 2\nถ้า x > 1\n  พิมพ์ \"มาก\"\nไม่เช่นนั้น\n  พิมพ์ \"น้อย\"\nจบ",
            "มาก");
    eval_ok("if false branch",
            "กำหนด x = 0\nถ้า x > 1\n  พิมพ์ \"มาก\"\nไม่เช่นนั้น\n  พิมพ์ \"น้อย\"\nจบ",
            "น้อย");
    eval_ok("nested if blocks",
            "กำหนด x = 5\nถ้า x > 3\n  ถ้า x > 4\n    พิมพ์ \"สูง\"\n  จบ\nจบ",
            "สูง");
    eval_ok("while loop",
            "กำหนด i = 0\nกำหนด ผลรวม = 0\nขณะ i < 5\n  เปลี่ยน ผลรวม = ผลรวม + i\n  เปลี่ยน i = i + 1\nจบ\nพิมพ์ ผลรวม",
            "10");
    eval_ok("user function",
            "ฟังก์ชัน บวก(a, b)\n  คืน a + b\nจบ\nพิมพ์ บวก(3, 4)", "7");
    eval_ok("recursive factorial",
            "ฟังก์ชัน แฟกทอเรียล(n)\n  ถ้า n <= 1\n    คืน 1\n  จบ\n  คืน n * แฟกทอเรียล(n - 1)\nจบ\nพิมพ์ แฟกทอเรียล(5)",
            "120");
    eval_ok("function without return",
            "ฟังก์ชัน ว่าง()\nจบ\nพิมพ์ ว่าง()", "0");
    eval_ok("function locals shadow globals",
            "กำหนด x = 1\nฟังก์ชัน f()\n  กำหนด x = 7\n  คืน x\nจบ\nพิมพ์ f()\nพิมพ์ x",
            "7\n1");
    eval_ok("function assignment reaches globals",
            "กำหนด x = 1\nฟังก์ชัน f()\n  เปลี่ยน x = 9\n  คืน x\nจบ\nพิมพ์ f()\nพิมพ์ x",
            "9\n9");
    eval_ok("function parameters are local",
            "กำหนด x = 1\nฟังก์ชัน f(x)\n  เปลี่ยน x = x + 1\n  คืน x\nจบ\nพิมพ์ f(3)\nพิมพ์ x",
            "4\n1");
    eval_ok("boolean output spelling",
            "พิมพ์ จริง\nพิมพ์ เท็จ\nพิมพ์ 1 == 1\nพิมพ์ 1 == 2",
            "true\nfalse\ntrue\nfalse");
    eval_ok("numeric formatting",
            "พิมพ์ 7 / 2\nพิมพ์ 2 / 3\nพิมพ์ 1.0\nพิมพ์ -0.0\nพิมพ์ 10 % 4\nพิมพ์ -10 % 4",
            "3.5\n0.6666666667\n1\n0\n2\n-2");
    eval_ok("operator precedence",
            "พิมพ์ 1 + 2 * 3\nพิมพ์ (1 + 2) * 3\nพิมพ์ จริง หรือ เท็จ และ เท็จ\nพิมพ์ ไม่ 1 == 2",
            "7\n9\ntrue\ntrue");
    eval_ok("value equality and list rendering",
            "พิมพ์ \"x\" == \"x\"\nพิมพ์ 1 == \"1\"\nสตรีม s = \"x\", \"y\"\nรวบรวม\nแสดง",
            "true\nfalse\n[\"x\", \"y\"]");
    eval_ok("string escapes and unknown escape preservation",
            "พิมพ์ \"a\\nb\"\nพิมพ์ \"a\\tb\"\nพิมพ์ \"unknown \\q escape\"",
            "a\nb\na\tb\nunknown \\q escape");
    eval_ok("comments, CRLF and a multi-line string literal",
            "# comment\r\nพิมพ์ 1 # tail\r\nพิมพ์ \"line1\nline2\"\r\nพิมพ์ 3",
            "1\nline1\nline2\n3");
    eval_ok("collect twice wraps a list",
            "สตรีม n = 1, 2\nรวบรวม\nแสดง\nรวบรวม\nแสดง",
            "[1, 2]\n[[1, 2]]");
    eval_ok("count yields a scalar",
            "สตรีม n = 1, 2, 3\nนับ\nแสดง", "3");
    eval_ok("window larger than stream is empty",
            "สตรีม n = 1, 2\nหน้าต่าง 3\nนับ\nแสดง", "0");
    eval_ok("chunks do not overlap",
            "สตรีม n = 1, 2, 3, 4, 5\nก้อน 2\nแสดง",
            "[1, 2]\n[3, 4]\n[5]");
    eval_ok("chunk larger than stream is one chunk",
            "สตรีม n = 1, 2, 3\nก้อน 8\nแสดง", "[1, 2, 3]");
    eval_ok("string concatenation",
            "พิมพ์ \"ก\" + \"ข\"", "กข");
    eval_ok("truthiness and list length",
            "พิมพ์ ไม่ 0\nพิมพ์ ไม่ \"ก\"\nสตรีม n = 1, 2, 3\nหน้าต่าง 2\nแปลง ความยาว(ค่า)\nแสดง",
            "true\nfalse\n2\n2");
    eval_ok("Unicode code point length",
            "พิมพ์ ความยาว(\"กั่\")\nพิมพ์ ความยาว(\"\")", "3\n0");
    eval_ok("file reading and length",
            "พิมพ์ ความยาว(อ่านไฟล์(\".test-tmp/text.txt\"))", "4");
    eval_ok("file contents can be printed",
            "พิมพ์ อ่านไฟล์(\".test-tmp/text.txt\")", "ริล");
    eval_ok("empty program", "", "");
    eval_ok("source with comments only", "  \n# hi\n", "");

    puts("== language error paths ==");
    eval_fail_contains("assigning an undeclared variable",
                       "เปลี่ยน x = 1", "ประกาศด้วย `กำหนด` ก่อน");
    eval_fail_contains("unclosed block", "ถ้า จริง\nพิมพ์ 1",
                       "บล็อกไม่ถูกปิดด้วย `จบ`");
    eval_fail_contains("stray end marker", "จบ", "ไม่มีบล็อกที่เปิดอยู่");
    eval_fail_contains("stray else", "ไม่เช่นนั้น\nพิมพ์ 1",
                       "`ไม่เช่นนั้น` ต้องอยู่หลังบล็อก `ถ้า`");
    eval_fail_contains("unknown function", "พิมพ์ ไม่มี(1)",
                       "ไม่รู้จักฟังก์ชัน `ไม่มี`");
    eval_fail_contains("wrong argument count",
                       "ฟังก์ชัน บวก(a, b)\n  คืน a + b\nจบ\nพิมพ์ บวก(1)",
                       "ฟังก์ชัน `บวก` รับ 2 อาร์กิวเมนต์ แต่ได้รับ 1");
    eval_fail_contains("return outside a function", "คืน 3",
                       "ใช้ได้เฉพาะภายในฟังก์ชัน");
    eval_fail_contains("missing file", "พิมพ์ อ่านไฟล์(\".test-tmp/missing.txt\")",
                       "อ่านไฟล์");
    eval_fail_contains("division by zero", "สตรีม n = 4\nแปลง ค่า / (ค่า - 4)",
                       "Rill error [line 2]: หารด้วยศูนย์");
    eval_fail_contains("modulo by zero", "พิมพ์ 1 % 0", "หารเอาเศษด้วยศูนย์");
    eval_fail_contains("window zero", "สตรีม n = 1, 2\nหน้าต่าง 0",
                       "ขนาดของ หน้าต่าง ต้องเป็นจำนวนเต็มบวก");
    eval_fail_contains("sum on strings", "สตรีม n = \"ก\", \"ข\"\nรวม",
                       "`รวม` ต้องใช้ตัวเลข แต่พบ สตริง");
    eval_fail_contains("mixed windowed and scalar aggregation",
                       "สตรีม n = 1, 2\nรวบรวม\nรวม",
                       "ต้องใช้สตรีม แต่ค่าปัจจุบันเป็นสเกลาร์");
    eval_fail_contains("aggregate empty stream", "สตรีม n = 1\nกรอง เท็จ\nเฉลี่ย",
                       "คำนวณ เฉลี่ย จากสตรีมว่างไม่ได้");
    eval_fail_contains("undeclared stream", "จาก ไม่มี",
                       "ไม่พบสตรีม `ไม่มี` ที่ประกาศไว้");
    eval_fail_contains("transform without current stream", "แปลง ค่า + 1",
                       "ต้องมีสตรีมที่ใช้งานอยู่");
    eval_fail_exact("unknown command line", "สตรีม n = 1, 2\nบอส",
                    "Rill error [line 2]: ไม่รู้จักคำสั่ง `บอส`\n");
    eval_fail_contains("unknown variable", "พิมพ์ ไม่มีตัวแปร",
                       "ไม่รู้จักตัวแปร `ไม่มีตัวแปร`");
    eval_fail_contains("order comparison of strings", "พิมพ์ \"a\" < \"b\"",
                       "เปรียบเทียบได้เฉพาะตัวเลข");
    eval_fail_contains("addition type mismatch", "พิมพ์ 1 + \"ก\"",
                       "บวก ตัวเลข กับ สตริง ไม่ได้");
    eval_fail_contains("negating a string", "พิมพ์ -\"ก\"",
                       "ใส่เครื่องหมายลบกับ สตริง ไม่ได้");
    eval_fail_contains("built-in arity", "พิมพ์ ความยาว(1, 2)",
                       "รับอาร์กิวเมนต์เดียวเท่านั้น");
    eval_fail_contains("built-in type error", "พิมพ์ สัมบูรณ์(\"ก\")",
                       "สัมบูรณ์() ไม่รับค่า สตริง");
    eval_fail_contains("chained comparison", "พิมพ์ 1 < 2 < 3",
                       "มีโทเคนเกินมาหลังคำสั่ง");
    eval_fail_contains("duplicate function parameters",
                       "ฟังก์ชัน f(x, x)\nจบ", "พารามิเตอร์ `x` ซ้ำ");
    eval_fail_contains("forward reference is not resolved",
                       "ฟังก์ชัน f()\n  คืน g()\nจบ\nพิมพ์ f()",
                       "ไม่รู้จักฟังก์ชัน `g`");
    eval_fail_contains("top-level return runs earlier statements",
                       "พิมพ์ 1\nคืน 3", "ใช้ได้เฉพาะภายในฟังก์ชัน");
    eval_fail_contains("number with a missing fractional part",
                       "พิมพ์ 1.", "รูปแบบตัวเลขไม่ถูกต้อง");
    eval_fail_contains("unterminated string", "พิมพ์ \"ก",
                       "สตริงไม่ถูกปิดด้วยเครื่องหมายคำพูด");
    eval_fail_contains("exclamation without equals", "พิมพ์ !จริง",
                       "อักขระ `!` ไม่รู้จัก (ใช้ `ไม่` แทน)");
    eval_fail_contains("operator used as a statement", "ไม่ 1",
                       "เป็นตัวดำเนินการ ไม่ใช่คำสั่ง");

    puts("== Thai segmentation and no English aliases ==");
    eval_fail_contains("keyword glued to a name",
                       "สตรีมn = 1", "ไม่รู้จักคำสั่ง `สตรีมn`");
    eval_fail_contains("window keyword glued to a number",
                       "สตรีม n = 1\nหน้าต่าง3", "ไม่รู้จักคำสั่ง `หน้าต่าง3`");
    eval_fail_contains("old English keywords are rejected",
                       "สตรีม n = 1, 2\nstream n = 1, 2\nsum\nprint",
                       "ไม่รู้จักคำสั่ง `stream`");
    {
        char *args[] = {(char *)"eval",
                        (char *)"สตรีม n = 1, 2\nกรอง ค่า > 1", NULL};
        char *out;
        char *err;
        int code;
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("a space before the next token is enough", code, 0);
        free(out);
        free(err);
    }
    eval_ok("parenthesis separates a Thai keyword",
            "สตรีม n = 1, 2\nแปลง(ค่า)\nแสดง", "1\n2");

    snprintf(source, sizeof(source),
             "พิมพ์ ความยาว(อ่านไฟล์(\".test-tmp/text.txt\"))");
    {
        char *args[] = {(char *)"eval", source, NULL};
        char *out;
        char *err;
        int code;
        run_capture("", NULL, args, &out, &err, &code);
        strip_trailing_newlines(out);
        expect_code("file path can be passed to the C evaluator", code, 0);
        expect_eq("file path evaluator output", "4", out);
        free(out);
        free(err);
    }
}

static void test_examples(void) {
    const char *examples = "前端语言/示例/functions-loops-files.rll";
    char *args[] = {(char *)"run", (char *)examples, NULL};
    char *out;
    char *err;
    int code;
    char *source;
    puts("== bundled examples ==");
    run_example_ok("sliding-average", "前端语言/示例/sliding-average.rll",
                   "12.6666666667\n14.6666666667\n16.3333333333\n18.3333333333\n17");
    run_example_ok("filter-scale", "前端语言/示例/filter-scale.rll",
                   "80\n120\n200\n150");
    run_example_ok("chunk-count", "前端语言/示例/chunk-count.rll",
                   "3\n3\n3\n3");
    run_example_ok("named-streams", "前端语言/示例/named-streams.rll",
                   "[4, 8, 12]\n3 ตัวอักษร\n5 ตัวอักษร\n6 ตัวอักษร");
    run_capture("", NULL, args, &out, &err, &code);
    strip_trailing_newlines(out);
    expect_code("functions-loops-files example exits 0", code, 0);
    expect_eq("functions-loops-files example output",
              "1! = 1\n2! = 2\n3! = 6\n4! = 24\n5! = 120\nผลรวม = 153\n"
              "ไฟล์มี 37 ตัวอักษร",
              out);
    free(out);
    free(err);
    source = read_file_all(examples);
    expect_contains("the combined example defines a function", source,
                    "ฟังก์ชัน แฟกทอเรียล");
    expect_contains("the combined example uses a while loop", source,
                    "ขณะ i <= 5");
    expect_contains("the combined example reads a text file", source,
                    "อ่านไฟล์(\"前端语言/示例/greeting.txt\")");
    check(access("前端语言/示例/greeting.txt", F_OK) == 0,
          "the example text file exists");
    expect_not_contains("examples do not use English stream keywords", source,
                        "\nstream ");
    {
        const char *files[] = {
            "前端语言/示例/sliding-average.rll",
            "前端语言/示例/filter-scale.rll",
            "前端语言/示例/chunk-count.rll",
            "前端语言/示例/named-streams.rll",
            "前端语言/示例/functions-loops-files.rll"
        };
        size_t i;
        bool clean = true;
        for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
            char *text = read_file_all(files[i]);
            char *p;
            const char *words[] = {"stream ", "from ", "let ", "map ",
                                   "filter ", "window ", "chunk ", "sum ",
                                   "mean ", "min ", "max ", "count ",
                                   "collect ", "print "};
            p = text;
            while ((p = strstr(p, "\n")) != NULL) {
                p++;
                if (*p == '#') {
                    continue;
                }
                for (size_t w = 0; w < sizeof(words) / sizeof(words[0]); w++) {
                    if (strncmp(p, words[w], strlen(words[w])) == 0) {
                        clean = false;
                    }
                }
            }
            free(text);
        }
        check(clean, "every example uses Thai keywords only");
    }
    free(source);
}

static size_t utf8_codepoints(const char *s, size_t len) {
    size_t i;
    size_t count = 0;
    for (i = 0; i < len; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            count++;
        }
    }
    return count;
}

static size_t max_line_codepoints(const char *text) {
    size_t max = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        size_t count = utf8_codepoints(p, len);
        if (count > max) {
            max = count;
        }
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    return max;
}

static void test_tui(void) {
    char *out;
    char *err;
    int code;
    static const char *const dump_markers[] = {
        "ริล สตรีม", "rill://stream", "แผงแก้ไข", "แผงผลลัพธ์",
        "แผงการไหล", "เรียกใช้", "ตัวอย่าง", "ช่วยเหลือ", "แก้ไข",
        "สตรีม อุณหภูมิ", "12.6666666667", "ริล❯"
    };
    size_t i;
    puts("== TUI: plain-text dump ==");
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        (char *)"100", (char *)"--height", (char *)"30", NULL};
        run_capture("", NULL, args, &out, &err, &code);
    }
    expect_code("ui --dump exits 0", code, 0);
    expect_eq("ui --dump writes nothing to stderr", "", err);
    check(strchr(out, 0x1b) == NULL,
          "ui --dump is plain text with no ANSI escape codes");
    for (i = 0; i < sizeof(dump_markers) / sizeof(dump_markers[0]); i++) {
        char label[512];
        snprintf(label, sizeof(label), "dump shows %s", dump_markers[i]);
        expect_contains(label, out, dump_markers[i]);
    }
    {
        char label[256];
        snprintf(label, sizeof(label),
                 "dump frame has exactly 30 rows at --height 30");
        expect_code(label, (int)count_lines(out), 30);
        check(max_line_codepoints(out) <= 200,
              "dump rows stay within the requested frame");
    }
    free(out);
    free(err);

    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        (char *)"80", (char *)"--height", (char *)"24", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("ui --dump accepts --width 80 --height 24", code, 0);
        expect_code("dump frame has exactly 24 rows at --height 24",
                    (int)count_lines(out), 24);
        expect_contains("80-column dump still shows the title", out,
                        "ริล สตรีม");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        (char *)"40", (char *)"--height", (char *)"16", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("dump accepts the minimum 40x16 frame", code, 0);
        expect_code("minimum frame has exactly 16 rows", (int)count_lines(out),
                    16);
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        (char *)"10", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("invalid --width is rejected", code, 1);
        expect_contains("invalid --width explains the minimum", err,
                        "--width");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--height",
                        (char *)"8", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("invalid --height is rejected", code, 1);
        expect_contains("invalid --height explains the minimum", err,
                        "--height");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("a missing --width value is rejected", code, 1);
        expect_contains("missing --width value names the option", err,
                        "--width");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--bogus", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("an unknown ui option is rejected", code, 1);
        expect_contains("unknown ui option names itself", err, "--bogus");
        free(out);
        free(err);
    }

    puts("== TUI: piped interaction ==");
    {
        const char *input =
            "ช่วยเหลือ\nตัวอย่าง 2\nเรียกใช้\nล้าง\nแก้ไข\n"
            "สตรีม n = 1, 2, 3\nรวม\nแสดง\n:จบ\nเรียกใช้\n"
            "มุมมอง ร่องรอย\nออก\n";
        char *args[] = {(char *)"ui", (char *)"--width", (char *)"100",
                        (char *)"--height", (char *)"30", NULL};
        run_capture(input, NULL, args, &out, &err, &code);
        expect_code("piped Thai commands exit 0", code, 0);
        expect_eq("piped interaction writes nothing to stderr", "", err);
        expect_contains("piped interaction renders the help overlay", out,
                        "คำสั่งเทอร์มินัล");
        expect_contains("piped example 2 loads the filter example", out,
                        "ตัวอย่าง 2 · กรองแล้วขยาย");
        expect_contains("piped run reports success", out,
                        "เรียกใช้แล้ว · สำเร็จ");
        expect_contains("piped edit and run show the scalar result", out,
                        "สเกลาร์ 6");
        expect_contains("piped view switch reaches trace", out,
                        "มุมมอง · ร่องรอย");
        expect_contains("trace frame highlights the trace tab", out,
                        "▸ ◫ ร่องรอย");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--width", (char *)"90",
                        (char *)"--height", (char *)"20", NULL};
        run_capture("ออก\n", "1", args, &out, &err, &code);
        expect_code("forced-color TUI exits 0", code, 0);
        expect_eq("forced-color TUI writes nothing to stderr", "", err);
        check(strchr(out, 0x1b) != NULL,
              "interactive renderer emits ANSI escape codes");
        check(contains(out, "\x1b[0m"),
              "ANSI frames reset colours before returning to the shell");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--width", (char *)"90",
                        (char *)"--height", (char *)"20", (char *)"--no-color",
                        NULL};
        run_capture("ออก\n", "1", args, &out, &err, &code);
        expect_code("--no-color TUI exits 0", code, 0);
        check(strchr(out, 0x1b) == NULL,
              "--no-color suppresses ANSI even with RILL_FORCE_COLOR");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", NULL};
        run_capture("บอส\nออก\n", NULL, args, &out, &err, &code);
        expect_code("piped unknown command does not crash", code, 0);
        expect_contains("piped unknown command reports the Thai error", out,
                        "ไม่รู้จักคำสั่ง `บอส`");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", NULL};
        run_capture("ออก\n", NULL, args, &out, &err, &code);
        expect_code("piped quit exits 0", code, 0);
        expect_contains("piped quit rendered at least one frame", out, "ริล❯");
        free(out);
        free(err);
    }
    {
        char *args[] = {NULL};
        run_capture("ออก\n", NULL, args, &out, &err, &code);
        expect_code("running rill with no arguments starts the TUI", code, 0);
        expect_contains("no-argument TUI renders the browser", out,
                        "ริล สตรีม");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", NULL};
        run_capture("", NULL, args, &out, &err, &code);
        expect_code("immediate EOF exits the TUI cleanly", code, 0);
        expect_contains("EOF still renders the first frame", out, "ริล❯");
        free(out);
        free(err);
    }
    {
        char *args[] = {(char *)"ui", (char *)"--dump", (char *)"--width",
                        (char *)"100", (char *)"--height", (char *)"30", NULL};
        run_capture("", "1", args, &out, &err, &code);
        expect_code("forced-color dump still exits 0", code, 0);
        check(strchr(out, 0x1b) == NULL,
              "ui --dump remains plain text even with RILL_FORCE_COLOR");
        free(out);
        free(err);
    }
}

/* ------------------------------------------------------------------------- */
/* Real terminal (pseudo-terminal) interaction                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Capture;

static void capture_init(Capture *c) {
    c->data = NULL;
    c->len = 0;
    c->cap = 0;
}

static void capture_reset(Capture *c) {
    c->len = 0;
    if (c->data) {
        c->data[0] = '\0';
    }
}

static void capture_free(Capture *c) {
    free(c->data);
    c->data = NULL;
    c->len = 0;
    c->cap = 0;
}

static void capture_append(Capture *c, const char *data, size_t len) {
    if (c->len + len + 1 > c->cap) {
        size_t cap = c->cap ? c->cap : 4096;
        while (c->len + len + 1 > cap) {
            cap *= 2;
        }
        c->data = realloc(c->data, cap);
        if (!c->data) {
            fputs("test: out of memory\n", stderr);
            exit(2);
        }
        c->cap = cap;
    }
    if (len) {
        memcpy(c->data + c->len, data, len);
    }
    c->len += len;
    c->data[c->len] = '\0';
}

static bool capture_has(const Capture *c, const char *needle) {
    return contains(c->data ? c->data : "", needle);
}

static char *capture_text(const Capture *c) {
    char *p = xmalloc(c->len + 1);
    if (c->len) {
        memcpy(p, c->data ? c->data : "", c->len);
    }
    p[c->len] = '\0';
    return p;
}

typedef struct {
    int fd;
    pid_t pid;
    bool reaped;
} PtySession;

static bool pty_spawn(const char *exe, int rows, int cols, PtySession *session) {
    int master = -1;
    struct winsize ws;
    pid_t pid;

    memset(&ws, 0, sizeof(ws));
    ws.ws_row = (unsigned short)rows;
    ws.ws_col = (unsigned short)cols;
    pid = forkpty(&master, NULL, NULL, &ws);
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        unsetenv("COLUMNS");
        unsetenv("LINES");
        unsetenv("RILL_FORCE_COLOR");
        setenv("TERM", "xterm-256color", 1);
        execl(exe, exe, "ui", (char *)NULL);
        _exit(127);
    }
    {
        int flags = fcntl(master, F_GETFL, 0);
        if (flags >= 0) {
            (void)fcntl(master, F_SETFL, flags | O_NONBLOCK);
        }
    }
    session->fd = master;
    session->pid = pid;
    session->reaped = false;
    return true;
}

/* 1 = data read, 0 = idle timeout, -1 = EOF/error. */
static int pty_pump(PtySession *session, Capture *capture, int timeout_ms) {
    struct pollfd pfd;
    int ready;
    char chunk[8192];
    ssize_t n;

    pfd.fd = session->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    do {
        ready = poll(&pfd, 1, timeout_ms);
    } while (ready < 0 && errno == EINTR);
    if (ready == 0) {
        return 0;
    }
    if (ready < 0) {
        return -1;
    }
    do {
        n = read(session->fd, chunk, sizeof(chunk));
    } while (n < 0 && errno == EINTR);
    if (n > 0) {
        capture_append(capture, chunk, (size_t)n);
        return 1;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    return -1;
}

static bool pty_wait_for(PtySession *session, Capture *capture,
                         const char *first, const char *second,
                         int timeout_ms) {
    int elapsed = 0;
    for (;;) {
        bool first_ok = !first || capture_has(capture, first);
        bool second_ok = !second || capture_has(capture, second);
        int result;
        if (first_ok && second_ok) {
            return true;
        }
        if (elapsed >= timeout_ms) {
            return false;
        }
        result = pty_pump(session, capture, 25);
        elapsed += 25;
        if (result < 0) {
            return (!first || capture_has(capture, first)) &&
                   (!second || capture_has(capture, second));
        }
    }
}

static void pty_drain(PtySession *session, Capture *capture) {
    int idle = 0;
    while (idle < 3) {
        int result = pty_pump(session, capture, 25);
        if (result == 1) {
            idle = 0;
        } else if (result == 0) {
            idle++;
        } else {
            break;
        }
    }
}

static bool pty_send_all(PtySession *session, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(session->fd, data + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void pty_dispose(PtySession *session, bool terminate) {
    if (session->fd >= 0) {
        close(session->fd);
        session->fd = -1;
    }
    if (!session->reaped && session->pid > 0) {
        if (terminate) {
            (void)kill(session->pid, SIGKILL);
        }
        (void)waitpid(session->pid, NULL, 0);
        session->reaped = true;
    }
}

static bool pty_finish(PtySession *session, Capture *capture, int timeout_ms,
                       int *status_out) {
    int elapsed = 0;
    int status;

    for (;;) {
        int result = pty_pump(session, capture, 25);
        if (result < 0) {
            break;
        }
        elapsed += 25;
        if (elapsed >= timeout_ms) {
            return false;
        }
    }
    if (waitpid(session->pid, &status, 0) < 0) {
        return false;
    }
    session->reaped = true;
    close(session->fd);
    session->fd = -1;
    *status_out = status;
    return true;
}

static char *pty_exchange(PtySession *session, Capture *capture,
                          const char *command, const char *first,
                          const char *second, int timeout_ms, bool *ok) {
    *ok = false;
    capture_reset(capture);
    if (command) {
        if (!pty_send_all(session, command, strlen(command))) {
            return NULL;
        }
    }
    if (!pty_wait_for(session, capture, first, second, timeout_ms)) {
        return NULL;
    }
    pty_drain(session, capture);
    *ok = true;
    return capture_text(capture);
}

static char *strip_ansi_copy(const char *data, size_t len) {
    Capture out;
    size_t i = 0;
    capture_init(&out);
    while (i < len) {
        unsigned char ch = (unsigned char)data[i];
        if (ch == 0x1b) {
            if (i + 1 < len && data[i + 1] == '[') {
                i += 2;
                while (i < len &&
                       !(data[i] >= '@' && data[i] <= '~')) {
                    i++;
                }
                if (i < len) {
                    i++;
                }
            } else if (i + 1 < len) {
                i += 2;
            } else {
                i++;
            }
            continue;
        }
        if (ch != '\r') {
            capture_append(&out, data + i, 1);
        }
        i++;
    }
    return capture_text(&out);
}

static bool plain_has_rule_of_width(const char *plain, int width) {
    const char *line = plain;
    size_t expected = (size_t)width * 3;
    const char rule[] = "\xE2\x94\x80";

    while (*line) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        if (len == expected) {
            bool ok = true;
            size_t i;
            for (i = 0; i < (size_t)width; i++) {
                if (memcmp(line + i * 3, rule, 3) != 0) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                return true;
            }
        }
        if (!nl) {
            break;
        }
        line = nl + 1;
    }
    return false;
}

static void test_tty_interaction(void) {
    PtySession session;
    Capture capture;
    bool ok;
    char *text;
    int status;

    puts("== TUI: real pseudo-terminal interaction ==");
    capture_init(&capture);
    if (!pty_spawn(rill_bin, 40, 120, &session)) {
        int saved_errno = errno;
        if (saved_errno == EPERM || saved_errno == EACCES) {
            skipped += 21;
            printf("skip  - real pseudo-terminal interaction (21 checks): "
                   "PTY creation is denied in this environment\n");
        } else {
            check(false, "a real pseudo-terminal session can be started");
        }
        capture_free(&capture);
        return;
    }
    text = pty_exchange(&session, &capture, NULL, "ริล❯", NULL, 5000, &ok);
    if (!ok) {
        check(false, "the real TTY renders its first frame and prompt");
        free(text);
        pty_dispose(&session, true);
        capture_free(&capture);
        return;
    }
    check(contains(text, "\x1b[2J\x1b[H"),
          "a real TTY receives the clear-screen frame sequence");
    check(contains(text, "\x1b[38;5;"),
          "a real TTY receives 256-colour ANSI styling");
    check(contains(text, "≈ ริล สตรีม") &&
              contains(text, "ริล❯") &&
              contains(text, "ตัวอย่าง 1 · ค่าเฉลี่ยเคลื่อนที่"),
          "the real TTY shows the title, example 1 status, and Thai prompt");
    {
        char *plain = strip_ansi_copy(capture.data, capture.len);
        check(count_lines(plain) == 40,
              "the real TTY uses the terminal height from ioctl");
        check(plain_has_rule_of_width(plain, 120),
              "the real TTY uses the terminal width from ioctl");
        free(plain);
    }
    free(text);

#define TTY_STEP(command, first, second, description)                       \
    do {                                                                    \
        text = pty_exchange(&session, &capture, (command), (first),         \
                            (second), 5000, &ok);                           \
        if (!ok) {                                                          \
            check(false, (description));                                    \
            free(text);                                                     \
            pty_dispose(&session, true);                                    \
            capture_free(&capture);                                         \
            return;                                                         \
        }                                                                   \
        check(contains(text, (first)) &&                                    \
                  (!(second) || contains(text, (second))),                  \
              (description));                                               \
        free(text);                                                         \
    } while (0)

    TTY_STEP("ช่วยเหลือ\n", "คำสั่งเทอร์มินัล (ภาษาไทย)", "ริล❯",
             "the help command shows the Thai overlay in a real TTY and "
             "returns to the prompt");
    TTY_STEP("ตัวอย่าง 2\n", "ตัวอย่าง 2 · กรองแล้วขยาย", "ริล❯",
             "example 2 loads as a new interactive frame");
    TTY_STEP("เรียกใช้\n", "เรียกใช้แล้ว · สำเร็จ", "ริล❯",
             "run reports success in a real TTY");
    text = pty_exchange(&session, &capture, "เรียกใช้\n", "80", "150", 5000,
                        &ok);
    if (ok) {
        check(contains(text, "80") && contains(text, "120") &&
                  contains(text, "200") && contains(text, "150"),
              "example 2 output is visible in the TUI flow");
    } else {
        check(false, "example 2 output is visible in the TUI flow");
    }
    free(text);
    TTY_STEP("แก้ไข\n", "แก้ไข · พิมพ์โค้ดหลายบรรทัด ปิดด้วย :จบ", "... ",
             "edit mode prompts for multi-line TTY input");
    TTY_STEP("สตรีม n = 1, 2, 3\nรวม\nแสดง\n:จบ\n",
             "แก้ไขแล้ว · 3 บรรทัด", "ริล❯",
             "multi-line TTY input is committed by :จบ");
    TTY_STEP("เรียกใช้\n", "สเกลาร์ 6", "เรียกใช้แล้ว · สำเร็จ",
             "running the edited TTY program shows scalar 6");
    TTY_STEP("มุมมอง ร่องรอย\n", "มุมมอง · ร่องรอย", "▸ ◫ ร่องรอย",
             "the view command switches the active tab in a real TTY");
    TTY_STEP("บอส\n", "ไม่รู้จักคำสั่ง `บอส`", "ริล❯",
             "an unknown TTY command renders the Thai error and prompt");
    TTY_STEP("ตัวอย่าง 3\n", "ตัวอย่าง 3 · นับความยาวก้อน", "ริล❯",
             "interactive example selection recovers from the error");
    TTY_STEP("ล้าง\n", "ล้างแล้ว", "ริล❯",
             "clear resets the interactive workspace");
    text = pty_exchange(&session, &capture, "มุมมอง การไหล\n",
                        "# ว่าง — พิมพ์ แก้ไข",
                        "ริล❯", 5000, &ok);
    if (ok) {
        check(contains(text, "# ว่าง — พิมพ์ แก้ไข") &&
                  contains(text, "▸ 〜 การไหล"),
              "after clear, switching back to flow shows the empty-editor hint");
    } else {
        check(false,
              "after clear, switching back to flow shows the empty-editor hint");
    }
    free(text);

    capture_reset(&capture);
    if (!pty_send_all(&session, "ออก\n", strlen("ออก\n"))) {
        check(false, "the quit command can be written to the TTY");
        pty_dispose(&session, true);
        capture_free(&capture);
        return;
    }
    if (pty_finish(&session, &capture, 5000, &status)) {
        check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "the quit command exits a real TTY session with status 0");
        check(contains(capture.data ? capture.data : "", "\x1b[0m"),
              "the real TTY session resets colours on exit");
    } else {
        check(false, "the interactive TTY session exits after ออก");
        pty_dispose(&session, true);
    }
#undef TTY_STEP

    /* Ctrl-D on an empty line must behave like EOF. */
    {
        PtySession eof_session;
        if (pty_spawn(rill_bin, 24, 80, &eof_session)) {
            text = pty_exchange(&eof_session, &capture, NULL, "ริล❯", NULL,
                                5000, &ok);
            free(text);
            if (ok) {
                capture_reset(&capture);
                (void)pty_send_all(&eof_session, "\x04", 1);
                if (pty_finish(&eof_session, &capture, 5000, &status)) {
                    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                          "Ctrl-D on an empty TTY line exits cleanly");
                } else {
                    check(false, "Ctrl-D on an empty TTY line exits cleanly");
                    pty_dispose(&eof_session, true);
                }
            } else {
                check(false, "the Ctrl-D test session starts");
                pty_dispose(&eof_session, true);
            }
        } else {
            check(false, "the Ctrl-D test session starts");
        }
    }

    /* Ctrl-C is delivered by the terminal as SIGINT. */
    {
        PtySession int_session;
        if (pty_spawn(rill_bin, 24, 80, &int_session)) {
            text = pty_exchange(&int_session, &capture, NULL, "ริล❯", NULL,
                                5000, &ok);
            free(text);
            if (ok) {
                capture_reset(&capture);
                (void)pty_send_all(&int_session, "\x03", 1);
                if (pty_finish(&int_session, &capture, 5000, &status)) {
                    check(WIFSIGNALED(status) &&
                              WTERMSIG(status) == SIGINT,
                          "Ctrl-C interrupts a real TTY session with SIGINT");
                } else {
                    check(false,
                          "Ctrl-C interrupts a real TTY session with SIGINT");
                    pty_dispose(&int_session, true);
                }
            } else {
                check(false, "the Ctrl-C test session starts");
                pty_dispose(&int_session, true);
            }
        } else {
            check(false, "the Ctrl-C test session starts");
        }
    }

    capture_free(&capture);
}

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int send_all_fd(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int raw_http_exchange(int port, const char *request, size_t request_len,
                             char **out) {
    int fd;
    struct sockaddr_in addr;
    struct timeval timeout;
    char chunk[4096];
    size_t cap = 4096;
    size_t len = 0;
    char *raw = xmalloc(cap);
    ssize_t n;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        free(raw);
        return -1;
    }
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        free(raw);
        return -1;
    }
    if (send_all_fd(fd, request, request_len) < 0) {
        close(fd);
        free(raw);
        return -1;
    }
    for (;;) {
        n = recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            break;
        }
        if (len + (size_t)n + 1 > cap) {
            while (len + (size_t)n + 1 > cap) {
                cap *= 2;
            }
            raw = realloc(raw, cap);
            if (!raw) {
                fputs("test: out of memory\n", stderr);
                exit(2);
            }
        }
        memcpy(raw + len, chunk, (size_t)n);
        len += (size_t)n;
    }
    close(fd);
    raw[len] = '\0';
    *out = raw;
    return 0;
}

static int http_call(int port, const char *method, const char *path,
                     const char *body, size_t body_len, char **out) {
    char header[2048];
    char *request;
    size_t header_len;
    int result;
    header_len = (size_t)snprintf(
        header, sizeof(header),
        "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: %zu\r\n"
        "Connection: close\r\n\r\n",
        method, path, body_len);
    request = xmalloc(header_len + body_len + 1);
    memcpy(request, header, header_len);
    if (body_len) {
        memcpy(request + header_len, body, body_len);
    }
    result = raw_http_exchange(port, request, header_len + body_len, out);
    free(request);
    return result;
}

static int http_status(const char *raw) {
    return atoi(raw + strlen("HTTP/1.1 "));
}

static const char *http_body(char *raw) {
    const char *marker = strstr(raw, "\r\n\r\n");
    return marker ? marker + 4 : raw + strlen(raw);
}

static bool http_header_has(const char *raw, const char *needle) {
    const char *end = strstr(raw, "\r\n\r\n");
    size_t len = end ? (size_t)(end - raw) : strlen(raw);
    char *header = xmalloc(len + 1);
    bool found;
    memcpy(header, raw, len);
    header[len] = '\0';
    found = contains_ci(header, needle);
    free(header);
    return found;
}

static int reserve_ephemeral_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int port = -1;
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    close(fd);
    return port;
}

static pid_t start_server(int *out_port) {
    int attempt;
    for (attempt = 0; attempt < 6; attempt++) {
        int port = reserve_ephemeral_port();
        pid_t pid;
        int i;
        char *raw = NULL;
        if (port <= 0) {
            continue;
        }
        pid = fork();
        if (pid < 0) {
            return -1;
        }
        if (pid == 0) {
            char port_text[32];
            int log_fd = open(".test-tmp/server.log",
                              O_WRONLY | O_CREAT | O_TRUNC, 0600);
            snprintf(port_text, sizeof(port_text), "%d", port);
            setenv("RILL_PORT", port_text, 1);
            unsetenv("COLUMNS");
            unsetenv("LINES");
            if (log_fd >= 0) {
                dup2(log_fd, STDOUT_FILENO);
                dup2(log_fd, STDERR_FILENO);
                close(log_fd);
            }
            execl(rill_bin, rill_bin, "serve", (char *)NULL);
            _exit(127);
        }
        for (i = 0; i < 50; i++) {
            if (http_call(port, "GET", "/api/health", "", 0, &raw) == 0) {
                int ok = http_status(raw) == 200 &&
                         strcmp(http_body(raw), "ok") == 0;
                free(raw);
                raw = NULL;
                if (ok) {
                    *out_port = port;
                    server_pid = pid;
                    return pid;
                }
            }
            sleep_ms(100);
        }
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
    }
    return -1;
}

static void test_http(void) {
    int port = 0;
    char *raw;
    const char *body;
    static const char *const summary_markers[] = {
        "Rill Stream TUI summary", "design: 100x30 cells",
        "ผัง \"ริล สตรีม\"", "หน้าต่าง \"พื้นที่ทำงาน\"", "ตัวแก้ไข",
        "ผลลัพธ์", "รายการสตรีม", "เส้นเวลา", "when help",
        "when view \"การไหล\"", "when view \"ร่องรอย\"",
        "size 100%x100%-8", "palette:", "เน้น=79"
    };
    static const char *const forbidden_web_words[] = {
        "canvas", "html", "css", "javascript", "pixel", "1440"
    };
    size_t i;

    puts("== HTTP API ==");
    if (start_server(&port) < 0) {
        check(false, "serve starts on an allocated port");
        return;
    }
    {
        char label[128];
        snprintf(label, sizeof(label), "serve starts on allocated port %d",
                 port);
        check(true, label);
    }
    {
        char *log = read_file_all(".test-tmp/server.log");
        expect_contains("serve prints its listening address", log,
                        "Rill Stream listening on http://127.0.0.1:");
        free(log);
    }

    if (http_call(port, "GET", "/api/health", "", 0, &raw) == 0) {
        expect_code("GET /api/health returns 200", http_status(raw), 200);
        expect_eq("GET /api/health returns ok", "ok", http_body(raw));
    } else {
        check(false, "GET /api/health connects");
    }
    free(raw);
    raw = NULL;
    if (http_call(port, "GET", "/api/health?probe=1", "", 0, &raw) == 0) {
        expect_eq("GET /api/health with a query string returns ok", "ok",
                  http_body(raw));
    } else {
        check(false, "GET /api/health with a query connects");
    }
    free(raw);
    raw = NULL;

    if (http_call(port, "GET", "/", "", 0, &raw) == 0) {
        expect_code("GET / returns 200", http_status(raw), 200);
        check(http_header_has(raw, "Content-Type: text/plain"),
              "GET / is served as plain text");
        expect_contains("GET / explains how to start the TUI",
                        http_body(raw), "run ./rill ui");
        expect_contains("GET / names the TUI browser", http_body(raw),
                        "TUI browser");
        expect_not_contains("GET / does not return HTML", http_body(raw),
                            "<html");
        expect_not_contains("GET / does not return Canvas", http_body(raw),
                            "<canvas");
    } else {
        check(false, "GET / connects");
    }
    free(raw);
    raw = NULL;

    if (http_call(port, "GET", "/index.html", "", 0, &raw) == 0) {
        expect_code("GET /index.html is not served", http_status(raw), 404);
    } else {
        check(false, "GET /index.html connects");
    }
    free(raw);
    raw = NULL;

    if (http_call(port, "GET", "/api/ui", "", 0, &raw) == 0) {
        expect_code("GET /api/ui returns 200", http_status(raw), 200);
        body = http_body(raw);
        for (i = 0; i < sizeof(summary_markers) / sizeof(summary_markers[0]);
             i++) {
            char label[256];
            snprintf(label, sizeof(label), "GET /api/ui reports %s",
                     summary_markers[i]);
            expect_contains(label, body, summary_markers[i]);
        }
        expect_not_contains("GET /api/ui no longer returns DSL source", body,
                            "สตรีม ผัง =");
        expect_not_contains("GET /api/ui no longer returns a DSL version",
                            body, "ริลลุย 1");
        expect_not_contains("GET /api/ui does not return HTML", body, "<html");
        check(!contains(body, "{") && !contains(body, "}") &&
                  !contains(body, "include_str"),
              "UI summary is plain prose, not DSL source");
        {
            char lower[8192];
            size_t n = strlen(body);
            bool clean = true;
            if (n >= sizeof(lower)) {
                n = sizeof(lower) - 1;
            }
            for (i = 0; i < n; i++) {
                lower[i] = (char)tolower((unsigned char)body[i]);
            }
            lower[n] = '\0';
            for (i = 0;
                 i < sizeof(forbidden_web_words) /
                         sizeof(forbidden_web_words[0]);
                 i++) {
                if (contains(lower, forbidden_web_words[i])) {
                    clean = false;
                }
            }
            check(clean, "UI summary contains no Canvas/HTML concepts");
        }
    } else {
        check(false, "GET /api/ui connects");
    }
    free(raw);
    raw = NULL;

    {
        const char *source = "สตรีม n = 1, 2, 3\nรวม\nแสดง\n";
        if (http_call(port, "POST", "/api/run", source, strlen(source),
                      &raw) == 0) {
            char *body_copy = xstrdup(http_body(raw));
            strip_trailing_newlines(body_copy);
            expect_eq("POST /api/run returns output", "6", body_copy);
            free(body_copy);
            check(http_header_has(raw, "X-Lang-Status: ok"),
                  "POST /api/run sets X-Lang-Status: ok");
            check(http_header_has(raw, "Content-Type: text/plain"),
                  "POST /api/run returns plain text");
        } else {
            check(false, "POST /api/run connects");
        }
        free(raw);
        raw = NULL;
    }
    {
        const char *source = "สตรีม n = 1, 2\nบอส\n";
        if (http_call(port, "POST", "/api/run", source, strlen(source),
                      &raw) == 0) {
            check(http_header_has(raw, "X-Lang-Status: error"),
                  "POST /api/run sets X-Lang-Status: error");
            expect_contains("POST /api/run error body carries the Thai line",
                            http_body(raw),
                            "Rill error [line 2]: ไม่รู้จักคำสั่ง `บอส`");
        } else {
            check(false, "POST /api/run error case connects");
        }
        free(raw);
        raw = NULL;
    }
    {
        const char *source = "สตรีม n = 1, 2, 3\nหน้าต่าง 2\nแสดง\n";
        if (http_call(port, "POST", "/api/analyze", source, strlen(source),
                      &raw) == 0) {
            body = http_body(raw);
            expect_contains("POST /api/analyze reports window kind", body,
                            "\"kind\":\"windows\"");
            expect_contains("POST /api/analyze returns sliding windows", body,
                            "\"windows\":[[\"1\",\"2\"],[\"2\",\"3\"]]");
            expect_contains("POST /api/analyze lists declared streams", body,
                            "\"name\":\"n\",\"len\":3");
        } else {
            check(false, "POST /api/analyze connects");
        }
        free(raw);
        raw = NULL;
    }
    {
        const char *source = "สตรีม n = 1, 2\nบอส\n";
        if (http_call(port, "POST", "/api/analyze", source, strlen(source),
                      &raw) == 0) {
            body = http_body(raw);
            expect_contains("POST /api/analyze reports JSON error status", body,
                            "\"status\":\"error\"");
            expect_contains("POST /api/analyze reports the error line", body,
                            "\"line\":2");
        } else {
            check(false, "POST /api/analyze error connects");
        }
        free(raw);
        raw = NULL;
    }
    if (http_call(port, "GET", "/unknown", "", 0, &raw) == 0) {
        expect_code("unknown path returns 404", http_status(raw), 404);
    } else {
        check(false, "unknown path connects");
    }
    free(raw);
    raw = NULL;
    if (http_call(port, "BREW", "/api/run", "", 0, &raw) == 0) {
        expect_code("unknown method returns 405", http_status(raw), 405);
    } else {
        check(false, "unknown method connects");
    }
    free(raw);
    raw = NULL;
    {
        const char *malformed = "THIS IS NOT HTTP\r\n\r\n";
        if (raw_http_exchange(port, malformed, strlen(malformed), &raw) == 0) {
            expect_contains("malformed request gets 400 without crashing", raw,
                            "400 Bad Request");
        } else {
            check(false, "malformed request connects");
        }
        free(raw);
        raw = NULL;
    }
    if (http_call(port, "GET", "/api/health", "", 0, &raw) == 0) {
        expect_eq("server still healthy after malformed traffic", "ok",
                  http_body(raw));
    } else {
        check(false, "server still healthy after malformed traffic");
    }
    free(raw);
    raw = NULL;

    if (http_call(port, "POST", "/api/any", "", 0, &raw) == 0) {
        expect_code("unknown POST path returns 404", http_status(raw), 404);
    } else {
        check(false, "unknown POST path connects");
    }
    free(raw);
    raw = NULL;

    kill(server_pid, SIGTERM);
    waitpid(server_pid, NULL, 0);
    server_pid = -1;
    check(true, "server process stopped");
    if (http_call(port, "GET", "/api/health", "", 0, &raw) != 0) {
        check(true, "no service is left behind after shutdown");
    } else {
        check(false, "no service is left behind after shutdown");
        free(raw);
    }
}

static bool setup_root(const char *binary_argument) {
    char resolved[PATH_MAX];
    char root[PATH_MAX];
    char cwd[PATH_MAX];
    char *slash;
    if (!realpath(binary_argument, resolved)) {
        perror("realpath");
        return false;
    }
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        char probe[PATH_MAX];
        snprintf(probe, sizeof(probe), "%s/后端语言/解释器/c版/src", cwd);
        if (access(probe, F_OK) == 0) {
            rill_bin = xstrdup(resolved);
            return true;
        }
    }
    snprintf(root, sizeof(root), "%s", resolved);
    /* <root>/后端语言/解释器/c版/rill -> go up three directories. */
    for (int level = 0; level < 3; level++) {
        slash = strrchr(root, '/');
        if (!slash) {
            return false;
        }
        *slash = '\0';
    }
    if (root[0] == '\0') {
        strcpy(root, "/");
    }
    if (chdir(root) != 0) {
        perror("chdir");
        return false;
    }
    rill_bin = xstrdup(resolved);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: test_rill <path-to-rill>\n", stderr);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    if (!setup_root(argv[1])) {
        return 2;
    }
    remove_tree(".test-tmp");
    if (mkdir(".test-tmp", 0700) != 0 && errno != EEXIST) {
        perror("mkdir .test-tmp");
        return 2;
    }
    write_file_all(".test-tmp/text.txt", "ริล\n");

    test_repository_and_build();
    test_help();
    test_language_semantics();
    test_examples();
    test_tui();
    test_tty_interaction();
    test_http();

    remove_tree(".test-tmp");
    if (skipped) {
        printf("\npassed: %d, skipped: %d, failed: %d\n", passed, skipped,
               failed);
    } else {
        printf("\npassed: %d, failed: %d\n", passed, failed);
    }
    free(rill_bin);
    return failed == 0 ? 0 : 1;
}
