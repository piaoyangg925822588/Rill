#include "rill.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Value value_num(double n) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VALUE_NUM;
    v.as.num = n;
    return v;
}

Value value_bool(int b) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VALUE_BOOL;
    v.as.boolean = b != 0;
    return v;
}

Value value_str(char *owned) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VALUE_STR;
    v.as.str = owned ? owned : xstrdup("");
    return v;
}

Value value_str_copy(const char *s) {
    return value_str(xstrdup(s ? s : ""));
}

Value value_list(ValueArray items) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VALUE_LIST;
    v.as.list = items;
    return v;
}

Value value_copy(const Value *v) {
    Value out;
    memset(&out, 0, sizeof(out));
    if (!v) {
        return value_num(0);
    }
    switch (v->kind) {
    case VALUE_NUM:
        return value_num(v->as.num);
    case VALUE_BOOL:
        return value_bool(v->as.boolean);
    case VALUE_STR:
        return value_str_copy(v->as.str);
    case VALUE_LIST:
        out.kind = VALUE_LIST;
        out.as.list = value_array_copy(&v->as.list);
        return out;
    }
    return value_num(0);
}

void value_free(Value *v) {
    if (!v) {
        return;
    }
    if (v->kind == VALUE_STR) {
        free(v->as.str);
    } else if (v->kind == VALUE_LIST) {
        value_array_free(&v->as.list);
    }
    memset(v, 0, sizeof(*v));
}

void value_array_free(ValueArray *a) {
    size_t i;
    if (!a) {
        return;
    }
    for (i = 0; i < a->len; i++) {
        value_free(&a->items[i]);
    }
    free(a->items);
    a->items = NULL;
    a->len = 0;
    a->cap = 0;
}

ValueArray value_array_copy(const ValueArray *a) {
    ValueArray out;
    size_t i;
    memset(&out, 0, sizeof(out));
    if (!a || a->len == 0) {
        return out;
    }
    out.items = xmalloc(a->len * sizeof(Value));
    out.cap = a->len;
    out.len = a->len;
    for (i = 0; i < a->len; i++) {
        out.items[i] = value_copy(&a->items[i]);
    }
    return out;
}

void value_array_push(ValueArray *a, Value v) {
    if (a->len == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 8;
        a->items = xrealloc(a->items, cap * sizeof(Value));
        a->cap = cap;
    }
    a->items[a->len++] = v;
}

bool value_array_all_windows(const ValueArray *a) {
    size_t i;
    if (!a || a->len == 0) {
        return false;
    }
    for (i = 0; i < a->len; i++) {
        if (a->items[i].kind != VALUE_LIST) {
            return false;
        }
    }
    return true;
}

bool value_truthy(const Value *v) {
    switch (v->kind) {
    case VALUE_NUM:
        return v->as.num != 0.0;
    case VALUE_STR:
        return v->as.str[0] != '\0';
    case VALUE_BOOL:
        return v->as.boolean != 0;
    case VALUE_LIST:
        return v->as.list.len != 0;
    }
    return false;
}

bool value_equal(const Value *a, const Value *b) {
    size_t i;
    if (a->kind != b->kind) {
        return false;
    }
    switch (a->kind) {
    case VALUE_NUM:
        return a->as.num == b->as.num;
    case VALUE_STR:
        return strcmp(a->as.str, b->as.str) == 0;
    case VALUE_BOOL:
        return a->as.boolean == b->as.boolean;
    case VALUE_LIST:
        if (a->as.list.len != b->as.list.len) {
            return false;
        }
        for (i = 0; i < a->as.list.len; i++) {
            if (!value_equal(&a->as.list.items[i], &b->as.list.items[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

const char *value_kind(const Value *v) {
    switch (v->kind) {
    case VALUE_NUM:
        return "ตัวเลข";
    case VALUE_STR:
        return "สตริง";
    case VALUE_BOOL:
        return "บูลีน";
    case VALUE_LIST:
        return "หน้าต่าง";
    }
    return "ค่า";
}

void fmt_num(char *out, size_t size, double v) {
    int n;
    size_t len;

    if (size == 0) {
        return;
    }
    if (v == 0.0) {
        snprintf(out, size, "0");
        return;
    }
    if (!isfinite(v)) {
        snprintf(out, size, "NaN");
        return;
    }
    if (trunc(v) == v && fabs(v) < 1e15) {
        snprintf(out, size, "%.0f", v);
        return;
    }
    n = snprintf(out, size, "%.10f", v);
    if (n < 0) {
        if (size > 1) {
            out[0] = '0';
            out[1] = '\0';
        }
        return;
    }
    len = strlen(out);
    while (len > 0 && out[len - 1] == '0') {
        out[--len] = '\0';
    }
    if (len > 0 && out[len - 1] == '.') {
        out[--len] = '\0';
    }
    if (len == 0 || strcmp(out, "-") == 0) {
        snprintf(out, size, "0");
    }
}

char *value_render(const Value *v, bool top) {
    StrBuf b;
    size_t i;
    char number[512];

    sb_init(&b);
    switch (v->kind) {
    case VALUE_NUM:
        fmt_num(number, sizeof(number), v->as.num);
        sb_puts(&b, number);
        break;
    case VALUE_STR:
        if (top) {
            sb_puts(&b, v->as.str);
        } else {
            const char *p = v->as.str;
            sb_putc(&b, '"');
            for (; *p; p++) {
                if (*p == '\\' || *p == '"') {
                    sb_putc(&b, '\\');
                }
                sb_putc(&b, *p);
            }
            sb_putc(&b, '"');
        }
        break;
    case VALUE_BOOL:
        sb_puts(&b, v->as.boolean ? "true" : "false");
        break;
    case VALUE_LIST:
        sb_putc(&b, '[');
        for (i = 0; i < v->as.list.len; i++) {
            char *item = value_render(&v->as.list.items[i], false);
            if (i != 0) {
                sb_puts(&b, ", ");
            }
            sb_puts(&b, item);
            free(item);
        }
        sb_putc(&b, ']');
        break;
    }
    return sb_detach(&b);
}

Stream stream_seq(ValueArray items) {
    Stream s;
    memset(&s, 0, sizeof(s));
    s.kind = STREAM_SEQ;
    s.seq = items;
    return s;
}

Stream stream_scalar(Value v) {
    Stream s;
    memset(&s, 0, sizeof(s));
    s.kind = STREAM_SCALAR;
    s.scalar = v;
    return s;
}

Stream stream_copy(const Stream *s) {
    if (s->kind == STREAM_SCALAR) {
        return stream_scalar(value_copy(&s->scalar));
    }
    return stream_seq(value_array_copy(&s->seq));
}

void stream_free(Stream *s) {
    if (!s) {
        return;
    }
    if (s->kind == STREAM_SCALAR) {
        value_free(&s->scalar);
    } else {
        value_array_free(&s->seq);
    }
    memset(s, 0, sizeof(*s));
}

void outcome_free(Outcome *o) {
    size_t i;
    if (!o) {
        return;
    }
    free(o->output);
    if (o->has_current) {
        stream_free(&o->current);
    }
    for (i = 0; i < o->stream_count; i++) {
        free(o->streams[i].name);
    }
    free(o->streams);
    memset(o, 0, sizeof(*o));
}
