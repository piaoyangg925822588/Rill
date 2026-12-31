#include "rill.h"

#include <ctype.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

/* ------------------------------------------------------------------------- */
/* Allocation                                                                 */
/* ------------------------------------------------------------------------- */

static void allocation_failed(void) {
    fputs("Rill: out of memory\n", stderr);
    exit(1);
}

void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) {
        allocation_failed();
    }
    return p;
}

void *xcalloc(size_t count, size_t size) {
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) {
        allocation_failed();
    }
    return p;
}

void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        allocation_failed();
    }
    return p;
}

char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = xmalloc(n + 1);
    memcpy(p, s, n + 1);
    return p;
}

char *xstrndup(const char *s, size_t len) {
    char *p = xmalloc(len + 1);
    memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

void rill_error_set(RillError *err, int line, const char *fmt, ...) {
    va_list ap;
    if (!err) {
        return;
    }
    err->line = line;
    va_start(ap, fmt);
    vsnprintf(err->msg, sizeof(err->msg), fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------- */
/* Byte strings                                                               */
/* ------------------------------------------------------------------------- */

void sb_init(StrBuf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void sb_free(StrBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void sb_reserve(StrBuf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    size_t cap;
    if (need <= b->cap) {
        return;
    }
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}

void sb_putc(StrBuf *b, char c) {
    sb_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void sb_putn(StrBuf *b, const void *data, size_t len) {
    if (len == 0) {
        return;
    }
    sb_reserve(b, len);
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
}

void sb_puts(StrBuf *b, const char *s) {
    sb_putn(b, s, strlen(s));
}

void sb_printf(StrBuf *b, const char *fmt, ...) {
    va_list ap;
    va_list copy;
    int n;

    va_start(ap, fmt);
    va_copy(copy, ap);
    n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return;
    }
    sb_reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

char *sb_detach(StrBuf *b) {
    char *out;
    if (!b->data) {
        out = xstrdup("");
    } else {
        b->data[b->len] = '\0';
        out = b->data;
    }
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    return out;
}

/* ------------------------------------------------------------------------- */
/* Arena                                                                      */
/* ------------------------------------------------------------------------- */

struct ArenaBlock {
    struct ArenaBlock *next;
    size_t used;
    size_t cap;
};

void arena_init(Arena *a) {
    a->head = NULL;
}

void *arena_alloc(Arena *a, size_t size) {
    ArenaBlock *b;
    const size_t align = 16;
    size_t wanted;
    unsigned char *base;
    void *result;

    if (size == 0) {
        size = 1;
    }
    wanted = (size + align - 1) & ~(size_t)(align - 1);
    b = a->head;
    if (!b || b->used + wanted > b->cap) {
        size_t cap = wanted > 65536 ? wanted : 65536;
        unsigned char *raw = xmalloc(sizeof(ArenaBlock) + cap + align);
        b = (ArenaBlock *)raw;
        b->next = a->head;
        b->used = 0;
        b->cap = cap;
        a->head = b;
    }
    base = (unsigned char *)(b + 1);
    base = (unsigned char *)(((uintptr_t)base + align - 1) & ~(uintptr_t)(align - 1));
    result = base + b->used;
    b->used += wanted;
    memset(result, 0, size);
    return result;
}

char *arena_strdup(Arena *a, const char *s) {
    size_t n = strlen(s);
    char *p = arena_alloc(a, n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void arena_free(Arena *a) {
    ArenaBlock *b = a->head;
    while (b) {
        ArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
}

/* ------------------------------------------------------------------------- */
/* Locale and UTF-8                                                           */
/* ------------------------------------------------------------------------- */

void rill_locale_init(void) {
    static const char *const candidates[] = {
        "UTF-8", "en_US.UTF-8", "C.UTF-8", ""
    };
    size_t i;

    for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (setlocale(LC_CTYPE, candidates[i]) != NULL) {
            break;
        }
    }
    (void)setlocale(LC_NUMERIC, "C");
}

size_t utf8_decode_one(const char *s, size_t len, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char c;
    uint32_t value;
    size_t need;
    size_t i;
    uint32_t minimum;

    if (len == 0) {
        *cp = 0;
        return 0;
    }
    c = p[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        need = 2;
        value = c & 0x1F;
        minimum = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        need = 3;
        value = c & 0x0F;
        minimum = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 4;
        value = c & 0x07;
        minimum = 0x10000;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    if (len < need) {
        *cp = 0xFFFD;
        return 1;
    }
    for (i = 1; i < need; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        value = (value << 6) | (uint32_t)(p[i] & 0x3F);
    }
    if (value < minimum || value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF)) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = value;
    return need;
}

size_t utf8_encode(uint32_t cp, char out[4]) {
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp > 0x10FFFF) {
        cp = 0xFFFD;
        out[0] = (char)0xEF;
        out[1] = (char)0xBF;
        out[2] = (char)0xBD;
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

size_t utf8_decode_len(const char *s, size_t len) {
    size_t i = 0;
    size_t count = 0;
    while (i < len) {
        uint32_t cp;
        size_t n = utf8_decode_one(s + i, len - i, &cp);
        i += n;
        count++;
    }
    return count;
}

size_t utf8_codepoint_count(const char *s, size_t len) {
    return utf8_decode_len(s, len);
}

bool utf8_valid(const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        size_t n;
        if (c < 0x80) {
            i++;
            continue;
        }
        n = utf8_decode_one(s + i, len - i, &cp);
        if (cp == 0xFFFD && !(n == 3 && i + 2 < len &&
                              (unsigned char)s[i] == 0xEF &&
                              (unsigned char)s[i + 1] == 0xBF &&
                              (unsigned char)s[i + 2] == 0xBD)) {
            /* A real encoded U+FFFD is accepted; malformed input is not. */
            return false;
        }
        i += n;
    }
    return true;
}

bool utf8_is_combining(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) ||
           cp == 0x0E31 ||
           (cp >= 0x0E34 && cp <= 0x0E3A) ||
           (cp >= 0x0E47 && cp <= 0x0E4E) ||
           (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x200B && cp <= 0x200D) ||
           (cp >= 0x20D0 && cp <= 0x20FF) ||
           (cp >= 0xFE20 && cp <= 0xFE2F);
}

int utf8_cluster_width(uint32_t first) {
    if (utf8_is_combining(first)) {
        return 0;
    }
    if ((first >= 0x1100 && first <= 0x115F) ||
        (first >= 0x2E80 && first <= 0xA4CF) ||
        (first >= 0xAC00 && first <= 0xD7A3) ||
        (first >= 0xF900 && first <= 0xFAFF) ||
        (first >= 0xFE30 && first <= 0xFE4F) ||
        (first >= 0xFF00 && first <= 0xFF60) ||
        (first >= 0xFFE0 && first <= 0xFFE6) ||
        (first >= 0x1F300 && first <= 0x1FAFF)) {
        return 2;
    }
    return 1;
}

bool unicode_is_alpha(uint32_t cp) {
    if (cp < 0x80) {
        return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    }
    /* Thai letters are common in Rill sources and are supported even when
       the process happens to run in a non-UTF-8 locale. */
    if ((cp >= 0x0E01 && cp <= 0x0E30) ||
        (cp >= 0x0E32 && cp <= 0x0E33) ||
        (cp >= 0x0E40 && cp <= 0x0E46)) {
        return true;
    }
    return iswalpha((wint_t)cp) != 0;
}

bool unicode_is_alnum(uint32_t cp) {
    if (cp < 0x80) {
        return (cp >= 'A' && cp <= 'Z') ||
               (cp >= 'a' && cp <= 'z') ||
               (cp >= '0' && cp <= '9');
    }
    if ((cp >= 0x0E01 && cp <= 0x0E30) ||
        (cp >= 0x0E32 && cp <= 0x0E33) ||
        (cp >= 0x0E40 && cp <= 0x0E46)) {
        return true;
    }
    return iswalnum((wint_t)cp) != 0;
}
