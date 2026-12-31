#include "rill.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static void usage(void) {
    puts("Rill — ภาษาสตรีมและหน้าต่าง · เทอร์มินัล TUI");
    puts("วิธีใช้:");
    puts("  rill                  เปิดเทอร์มินัล TUI แบบโต้ตอบ");
    puts("  rill ui               เปิดเทอร์มินัล TUI แบบโต้ตอบ");
    puts("  rill ui --dump        พิมพ์หนึ่งเฟรมเป็นข้อความล้วน");
    puts("  rill ui --width N --height N  กำหนดขนาดเฟรม");
    puts("  rill run <file.rll>   รันโปรแกรม Rill จากไฟล์");
    puts("  rill eval '<source>'  รันข้อความซอร์สโดยตรง");
    puts("  rill serve            เปิด API ที่ 127.0.0.1:8125 (ไม่ใช่ HTML)");
    puts("env: RILL_PORT ใช้กำหนดพอร์ต HTTP");
}

static bool read_source_file(const char *path, char **out, RillError *err) {
    FILE *f;
    StrBuf buf;
    char chunk[8192];
    size_t n;
    char *text;
    size_t text_len;
    int saved_errno = 0;

    *out = NULL;
    f = fopen(path, "rb");
    if (!f) {
        int open_errno = errno;
        rill_error_set(err, 0, "อ่านไฟล์ `%s` ไม่ได้: %s (os error %d)", path,
                       strerror(open_errno), open_errno);
        return false;
    }
    sb_init(&buf);
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        sb_putn(&buf, chunk, n);
    }
    if (ferror(f)) {
        saved_errno = errno;
    }
    fclose(f);
    if (saved_errno != 0) {
        sb_free(&buf);
        rill_error_set(err, 0, "อ่านไฟล์ `%s` ไม่ได้: %s (os error %d)", path,
                       strerror(saved_errno), saved_errno);
        return false;
    }
    text_len = buf.len;
    text = sb_detach(&buf);
    if (!utf8_valid(text, text_len) ||
        memchr(text, '\0', text_len) != NULL) {
        free(text);
        rill_error_set(err, 0,
                       "อ่านไฟล์ `%s` ไม่ได้: stream did not contain valid UTF-8",
                       path);
        return false;
    }
    *out = text;
    return true;
}

static int run_source(const char *source) {
    Outcome outcome;
    RillError err;
    memset(&outcome, 0, sizeof(outcome));
    memset(&err, 0, sizeof(err));
    if (!rill_execute(source, &outcome, &err)) {
        fprintf(stderr, "Rill error [line %d]: %s\n", err.line, err.msg);
        return 1;
    }
    if (outcome.output) {
        fputs(outcome.output, stdout);
    }
    fflush(stdout);
    outcome_free(&outcome);
    return 0;
}

static unsigned parse_port(const char *text) {
    unsigned value = 0;
    const char *p = text;
    if (!text || !*text) {
        return RILL_DEFAULT_PORT;
    }
    if (*p == '+') {
        p++;
    }
    if (!*p) {
        return RILL_DEFAULT_PORT;
    }
    for (; *p; p++) {
        unsigned digit;
        if (*p < '0' || *p > '9') {
            return RILL_DEFAULT_PORT;
        }
        digit = (unsigned)(*p - '0');
        if (value > (65535u - digit) / 10u) {
            return RILL_DEFAULT_PORT;
        }
        value = value * 10u + digit;
    }
    return value;
}

#ifdef __APPLE__
static bool running_from_app_bundle(void) {
    char executable[PATH_MAX];
    char resolved[PATH_MAX];
    uint32_t size = (uint32_t)sizeof(executable);
    const char *path;

    if (_NSGetExecutablePath(executable, &size) != 0) {
        return false;
    }
    path = realpath(executable, resolved) ? resolved : executable;
    return strstr(path, ".app/Contents/MacOS/") != NULL;
}

static int launch_in_terminal(void) {
    char executable[PATH_MAX];
    char resolved[PATH_MAX];
    uint32_t size = (uint32_t)sizeof(executable);
    const char *path;
    pid_t pid;
    int status = 0;

    if (_NSGetExecutablePath(executable, &size) != 0) {
        return 1;
    }
    path = realpath(executable, resolved) ? resolved : executable;
    pid = fork();
    if (pid < 0) {
        return 1;
    }
    if (pid == 0) {
        execl("/usr/bin/open", "open", "-a", "Terminal", path, (char *)NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) {
        return 1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return 1;
    }
    return 0;
}
#endif

int main(int argc, char **argv) {
    RillError err;
    int first_arg = 1;
    int args_argc;
    char **args;
    memset(&err, 0, sizeof(err));
    rill_locale_init();

    while (first_arg < argc && strncmp(argv[first_arg], "-psn_", 5) == 0) {
        first_arg++;
    }
    args_argc = argc - (first_arg - 1);
    args = argv + (first_arg - 1);

#ifdef __APPLE__
    if (args_argc >= 2 && strcmp(args[1], "--app-terminal") == 0) {
        return tui_run(args_argc - 2, args + 2);
    }
    if (args_argc == 1 && running_from_app_bundle() &&
        !isatty(STDIN_FILENO) && !isatty(STDOUT_FILENO)) {
        return launch_in_terminal();
    }
#endif

    if (args_argc == 1) {
        return tui_run(0, NULL);
    }
    if (strcmp(args[1], "ui") == 0) {
        return tui_run(args_argc - 2, args + 2);
    }
    if (strcmp(args[1], "run") == 0) {
        char *source;
        if (args_argc < 3) {
            fputs("Rill error [line 0]: `run` ต้องระบุพาธไฟล์\n", stderr);
            return 1;
        }
        if (!read_source_file(args[2], &source, &err)) {
            fprintf(stderr, "Rill error [line 0]: %s\n", err.msg);
            return 1;
        }
        {
            int code = run_source(source);
            free(source);
            return code;
        }
    }
    if (strcmp(args[1], "eval") == 0) {
        if (args_argc < 3) {
            fputs("Rill error [line 0]: `eval` ต้องระบุข้อความซอร์ส\n", stderr);
            return 1;
        }
        return run_source(args[2]);
    }
    if (strcmp(args[1], "serve") == 0) {
        const char *port_text = getenv("RILL_PORT");
        unsigned port = parse_port(port_text);
        if (!rill_http_serve(port, &err)) {
            fprintf(stderr, "Rill error [line 0]: %s\n", err.msg);
            return 1;
        }
        return 0;
    }
    if (strcmp(args[1], "-h") == 0 || strcmp(args[1], "--help") == 0) {
        usage();
        return 0;
    }
    fprintf(stderr, "Rill error [line 0]: ไม่รู้จักคำสั่ง `%s`\n", args[1]);
    usage();
    return 1;
}
