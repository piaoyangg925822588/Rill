#include "rill.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define MAX_HEADER_BYTES (128 * 1024)
#define MAX_BODY_BYTES (64u * 1024u * 1024u)

typedef struct {
    char *method;
    char *path;
    char *body;
    size_t body_len;
} HttpRequest;

static void request_free(HttpRequest *req) {
    free(req->method);
    free(req->path);
    free(req->body);
    memset(req, 0, sizeof(*req));
}

static bool send_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void respond(int fd, const char *status, const char *content_type,
                    const char *body, const char *extra_key,
                    const char *extra_value) {
    StrBuf head;
    size_t body_len = strlen(body);
    sb_init(&head);
    sb_printf(&head,
              "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
              "Connection: close\r\n",
              status, content_type, body_len);
    if (extra_key && extra_value) {
        sb_printf(&head, "%s: %s\r\n", extra_key, extra_value);
    }
    sb_puts(&head, "\r\n");
    (void)send_all(fd, head.data, head.len);
    (void)send_all(fd, body, body_len);
    sb_free(&head);
}

static bool contains_ci(const char *haystack, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        return true;
    }
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

/* Return 0 on success, 1 for a malformed request, 2 for an oversized body. */
static int read_request(int fd, HttpRequest *req) {
    StrBuf raw;
    char chunk[4096];
    int header_end = -1;
    size_t i;
    char *head;
    char *save = NULL;
    char *line;
    char *method = NULL;
    char *target = NULL;
    char *version = NULL;
    char *lsave = NULL;
    size_t content_length = 0;
    bool expect_continue = false;
    size_t head_len;
    size_t body_start;
    size_t init_body;
    size_t got;
    struct timeval timeout;

    memset(req, 0, sizeof(*req));
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sb_init(&raw);

    for (;;) {
        for (i = 0; i + 4 <= raw.len; i++) {
            if (memcmp(raw.data + i, "\r\n\r\n", 4) == 0) {
                header_end = (int)i;
                break;
            }
        }
        if (header_end >= 0) {
            break;
        }
        if (raw.len > MAX_HEADER_BYTES) {
            sb_free(&raw);
            return 1;
        }
        {
            ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
            if (n <= 0) {
                break;
            }
            sb_putn(&raw, chunk, (size_t)n);
        }
    }
    if (header_end < 0) {
        sb_free(&raw);
        return 1;
    }

    head_len = (size_t)header_end;
    head = xstrndup(raw.data, head_len);
    line = strtok_r(head, "\r\n", &save);
    if (!line) {
        free(head);
        sb_free(&raw);
        return 1;
    }
    method = strtok_r(line, " \t", &lsave);
    target = strtok_r(NULL, " \t", &lsave);
    version = strtok_r(NULL, " \t", &lsave);
    if (!method || !target || !version || strncmp(version, "HTTP/", 5) != 0) {
        free(head);
        sb_free(&raw);
        return 1;
    }
    req->method = xstrdup(method);
    {
        const char *q = strchr(target, '?');
        size_t path_len = q ? (size_t)(q - target) : strlen(target);
        req->path = xstrndup(target, path_len);
    }

    while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
        char *colon = strchr(line, ':');
        char *key;
        char *value;
        if (!colon) {
            continue;
        }
        *colon = '\0';
        key = line;
        value = colon + 1;
        while (*key == ' ' || *key == '\t') {
            key++;
        }
        while (*value == ' ' || *value == '\t') {
            value++;
        }
        if (strcasecmp(key, "content-length") == 0) {
            char *end = NULL;
            unsigned long long parsed;
            errno = 0;
            parsed = strtoull(value, &end, 10);
            if (end != value && errno == 0 && parsed <= SIZE_MAX) {
                content_length = (size_t)parsed;
            } else {
                content_length = 0;
            }
        } else if (strcasecmp(key, "expect") == 0 &&
                   contains_ci(value, "100-continue")) {
            expect_continue = true;
        }
    }
    free(head);
    if (content_length > MAX_BODY_BYTES) {
        request_free(req);
        sb_free(&raw);
        return 2;
    }
    body_start = (size_t)header_end + 4;
    if (expect_continue && raw.len <= body_start) {
        (void)send_all(fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
    }
    req->body = xmalloc(content_length + 1);
    init_body = raw.len > body_start ? raw.len - body_start : 0;
    if (init_body > content_length) {
        init_body = content_length;
    }
    if (init_body) {
        memcpy(req->body, raw.data + body_start, init_body);
    }
    got = init_body;
    while (got < content_length) {
        ssize_t n = recv(fd, req->body + got, content_length - got, 0);
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
    }
    req->body[got] = '\0';
    req->body_len = got;
    sb_free(&raw);
    return 0;
}

static char *utf8_lossy(const char *data, size_t len) {
    StrBuf out;
    size_t i = 0;
    sb_init(&out);
    while (i < len) {
        uint32_t cp;
        size_t n = utf8_decode_one(data + i, len - i, &cp);
        if ((unsigned char)data[i] == 0) {
            sb_puts(&out, "\xEF\xBF\xBD");
            i++;
        } else if (cp == 0xFFFD &&
                   !(n == 3 && i + 2 < len &&
                     (unsigned char)data[i] == 0xEF &&
                     (unsigned char)data[i + 1] == 0xBF &&
                     (unsigned char)data[i + 2] == 0xBD)) {
            sb_puts(&out, "\xEF\xBF\xBD");
            i++;
        } else {
            sb_putn(&out, data + i, n);
            i += n;
        }
    }
    return sb_detach(&out);
}

static void json_escape(StrBuf *out, const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    for (; *p; p++) {
        switch (*p) {
        case '\\':
            sb_puts(out, "\\\\");
            break;
        case '"':
            sb_puts(out, "\\\"");
            break;
        case '\n':
            sb_puts(out, "\\n");
            break;
        case '\r':
            break;
        case '\t':
            sb_puts(out, "\\t");
            break;
        default:
            if (*p < 0x20) {
                sb_printf(out, "\\u%04x", (unsigned)*p);
            } else {
                sb_putc(out, (char)*p);
            }
            break;
        }
    }
}

static void json_string(StrBuf *out, const char *s) {
    sb_putc(out, '"');
    json_escape(out, s);
    sb_putc(out, '"');
}

static char *analyze_json(const char *src) {
    Outcome outcome;
    RillError err;
    StrBuf out;

    memset(&outcome, 0, sizeof(outcome));
    memset(&err, 0, sizeof(err));
    sb_init(&out);
    if (!rill_execute(src, &outcome, &err)) {
        sb_printf(&out, "{\"status\":\"error\",\"line\":%d,\"error\":", err.line);
        json_string(&out, err.msg);
        sb_puts(&out, ",\"output\":\"\",\"kind\":\"none\",\"values\":[],"
                      "\"windows\":[],\"streams\":[]}");
        return sb_detach(&out);
    }
    {
        const char *kind = "none";
        ValueArray values;
        ValueArray windows;
        size_t i;
        memset(&values, 0, sizeof(values));
        memset(&windows, 0, sizeof(windows));
        if (outcome.has_current) {
            if (outcome.current.kind == STREAM_SCALAR) {
                kind = "scalar";
                value_array_push(&values,
                                 value_copy(&outcome.current.scalar));
            } else if (value_array_all_windows(&outcome.current.seq)) {
                kind = "windows";
                for (i = 0; i < outcome.current.seq.len; i++) {
                    value_array_push(
                        &windows,
                        value_copy(&outcome.current.seq.items[i]));
                }
            } else {
                kind = "stream";
                for (i = 0; i < outcome.current.seq.len; i++) {
                    value_array_push(&values,
                                     value_copy(&outcome.current.seq.items[i]));
                }
            }
        }
        sb_puts(&out, "{\"status\":\"ok\",\"line\":0,\"error\":\"\",\"output\":");
        json_string(&out, outcome.output ? outcome.output : "");
        sb_printf(&out, ",\"kind\":\"%s\",\"values\":[", kind);
        for (i = 0; i < values.len; i++) {
            char *text = value_render(&values.items[i], true);
            if (i) {
                sb_putc(&out, ',');
            }
            json_string(&out, text);
            free(text);
        }
        sb_puts(&out, "],\"windows\":[");
        for (i = 0; i < windows.len; i++) {
            size_t j;
            if (i) {
                sb_putc(&out, ',');
            }
            sb_putc(&out, '[');
            for (j = 0; j < windows.items[i].as.list.len; j++) {
                char *text =
                    value_render(&windows.items[i].as.list.items[j], true);
                if (j) {
                    sb_putc(&out, ',');
                }
                json_string(&out, text);
                free(text);
            }
            sb_putc(&out, ']');
        }
        sb_puts(&out, "],\"streams\":[");
        for (i = 0; i < outcome.stream_count; i++) {
            if (i) {
                sb_putc(&out, ',');
            }
            sb_puts(&out, "{\"name\":");
            json_string(&out, outcome.streams[i].name);
            sb_printf(&out, ",\"len\":%zu}", outcome.streams[i].len);
        }
        sb_puts(&out, "]}");
        value_array_free(&values);
        value_array_free(&windows);
    }
    outcome_free(&outcome);
    return sb_detach(&out);
}

static void *handle_client(void *arg) {
    int fd = (int)(intptr_t)arg;
    HttpRequest req;
    int status = read_request(fd, &req);

    if (status == 2) {
        respond(fd, "413 Payload Too Large", "text/plain; charset=utf-8",
                "payload too large\n", NULL, NULL);
    } else if (status != 0) {
        respond(fd, "400 Bad Request", "text/plain; charset=utf-8",
                "bad request\n", NULL, NULL);
    } else if (strcmp(req.method, "GET") == 0 &&
               strcmp(req.path, "/") == 0) {
        respond(fd, "200 OK", "text/plain; charset=utf-8",
                "Rill TUI browser\nrun ./rill ui\n", NULL, NULL);
    } else if (strcmp(req.method, "GET") == 0 &&
               strcmp(req.path, "/api/health") == 0) {
        respond(fd, "200 OK", "text/plain; charset=utf-8", "ok", NULL, NULL);
    } else if (strcmp(req.method, "GET") == 0 &&
               strcmp(req.path, "/api/ui") == 0) {
        char *summary = tui_ui_summary();
        respond(fd, "200 OK", "text/plain; charset=utf-8", summary, NULL, NULL);
        free(summary);
    } else if (strcmp(req.method, "POST") == 0 &&
               strcmp(req.path, "/api/run") == 0) {
        char *src = utf8_lossy(req.body ? req.body : "", req.body_len);
        Outcome outcome;
        RillError err;
        memset(&outcome, 0, sizeof(outcome));
        memset(&err, 0, sizeof(err));
        if (rill_execute(src, &outcome, &err)) {
            respond(fd, "200 OK", "text/plain; charset=utf-8",
                    outcome.output ? outcome.output : "", "X-Lang-Status", "ok");
            outcome_free(&outcome);
        } else {
            StrBuf text;
            sb_init(&text);
            sb_printf(&text, "Rill error [line %d]: %s\n", err.line, err.msg);
            respond(fd, "200 OK", "text/plain; charset=utf-8", text.data,
                    "X-Lang-Status", "error");
            sb_free(&text);
        }
        free(src);
    } else if (strcmp(req.method, "POST") == 0 &&
               strcmp(req.path, "/api/analyze") == 0) {
        char *src = utf8_lossy(req.body ? req.body : "", req.body_len);
        char *json = analyze_json(src);
        respond(fd, "200 OK", "application/json; charset=utf-8", json, NULL,
                NULL);
        free(json);
        free(src);
    } else if (strcmp(req.method, "GET") == 0 ||
               strcmp(req.method, "POST") == 0) {
        respond(fd, "404 Not Found", "text/plain; charset=utf-8",
                "not found\n", NULL, NULL);
    } else {
        respond(fd, "405 Method Not Allowed", "text/plain; charset=utf-8",
                "method not allowed\n", NULL, NULL);
    }
    request_free(&req);
    (void)shutdown(fd, SHUT_RDWR);
    close(fd);
    return NULL;
}

bool rill_http_serve(unsigned port, RillError *err) {
    int listener;
    int yes = 1;
    struct sockaddr_in addr;

    (void)signal(SIGPIPE, SIG_IGN);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        rill_error_set(err, 0, "ผูกพอร์ต 127.0.0.1:%u ไม่ได้: %s (os error %d)",
                       port, strerror(errno), errno);
        return false;
    }
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listener, 128) < 0) {
        int saved = errno;
        close(listener);
        rill_error_set(err, 0, "ผูกพอร์ต 127.0.0.1:%u ไม่ได้: %s (os error %d)",
                       port, strerror(saved), saved);
        return false;
    }
    printf("Rill Stream listening on http://127.0.0.1:%u\n", port);
    fflush(stdout);
    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) {
                continue;
            }
            continue;
        }
        {
            pthread_t thread;
            if (pthread_create(&thread, NULL, handle_client,
                               (void *)(intptr_t)client) == 0) {
                (void)pthread_detach(thread);
            } else {
                handle_client((void *)(intptr_t)client);
            }
        }
    }
}
