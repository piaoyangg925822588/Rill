#include "rill.h"
#include "frontend.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CALL_DEPTH 128
#define MAX_LOOP_STEPS 1000000ULL

/* ------------------------------------------------------------------------- */
/* Engine state                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *name;
    Value value;
} Binding;

typedef struct {
    Binding *items;
    size_t len;
    size_t cap;
} Scope;

typedef struct {
    char *name;
    char **params;
    size_t param_count;
    StmtList body;
} UserFunc;

typedef struct {
    char *name;
    ValueArray values;
} NamedStream;

typedef struct {
    Scope globals;
    Scope *scopes;
    size_t scope_count;
    size_t scope_cap;
    UserFunc *funcs;
    size_t func_count;
    size_t func_cap;
    NamedStream *streams;
    size_t stream_count;
    Stream current;
    bool has_current;
    StrBuf out;
    size_t call_depth;
    unsigned long long loop_steps;
} Engine;

static void scope_free(Scope *s) {
    size_t i;
    for (i = 0; i < s->len; i++) {
        value_free(&s->items[i].value);
    }
    free(s->items);
    memset(s, 0, sizeof(*s));
}

static Binding *scope_find(Scope *s, const char *name) {
    size_t i;
    for (i = 0; i < s->len; i++) {
        if (strcmp(s->items[i].name, name) == 0) {
            return &s->items[i];
        }
    }
    return NULL;
}

static void scope_define(Scope *s, const char *name, Value value) {
    Binding *slot = scope_find(s, name);
    if (slot) {
        value_free(&slot->value);
        slot->value = value;
        return;
    }
    if (s->len == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 8;
        s->items = xrealloc(s->items, cap * sizeof(Binding));
        s->cap = cap;
    }
    s->items[s->len].name = (char *)name;
    s->items[s->len].value = value;
    s->len++;
}

static void engine_init(Engine *e) {
    memset(e, 0, sizeof(*e));
    sb_init(&e->out);
}

static void engine_destroy(Engine *e) {
    size_t i;
    for (i = 0; i < e->scope_count; i++) {
        scope_free(&e->scopes[i]);
    }
    free(e->scopes);
    scope_free(&e->globals);
    free(e->funcs);
    for (i = 0; i < e->stream_count; i++) {
        free(e->streams[i].name);
        value_array_free(&e->streams[i].values);
    }
    free(e->streams);
    if (e->has_current) {
        stream_free(&e->current);
    }
    sb_free(&e->out);
    memset(e, 0, sizeof(*e));
}

static void engine_push_scope(Engine *e) {
    if (e->scope_count == e->scope_cap) {
        size_t cap = e->scope_cap ? e->scope_cap * 2 : 8;
        e->scopes = xrealloc(e->scopes, cap * sizeof(Scope));
        e->scope_cap = cap;
    }
    memset(&e->scopes[e->scope_count], 0, sizeof(Scope));
    e->scope_count++;
}

static void engine_pop_scope(Engine *e) {
    if (e->scope_count == 0) {
        return;
    }
    scope_free(&e->scopes[--e->scope_count]);
}

static void engine_declare(Engine *e, const char *name, Value value) {
    if (e->scope_count > 0) {
        scope_define(&e->scopes[e->scope_count - 1], name, value);
    } else {
        scope_define(&e->globals, name, value);
    }
}

static const Value *engine_lookup(const Engine *e, const char *name) {
    size_t i;
    for (i = e->scope_count; i > 0; i--) {
        Binding *b = scope_find(&e->scopes[i - 1], name);
        if (b) {
            return &b->value;
        }
    }
    {
        Binding *b = scope_find((Scope *)&e->globals, name);
        if (b) {
            return &b->value;
        }
    }
    return NULL;
}

static bool engine_assign(Engine *e, const char *name, Value value, int line,
                          RillError *err) {
    size_t i;
    for (i = e->scope_count; i > 0; i--) {
        Binding *b = scope_find(&e->scopes[i - 1], name);
        if (b) {
            value_free(&b->value);
            b->value = value;
            return true;
        }
    }
    {
        Binding *b = scope_find(&e->globals, name);
        if (b) {
            value_free(&b->value);
            b->value = value;
            return true;
        }
    }
    value_free(&value);
    rill_error_set(err, line, "ไม่รู้จักตัวแปร `%s`; ประกาศด้วย `กำหนด` ก่อน",
                   name);
    return false;
}

static UserFunc *engine_find_func(Engine *e, const char *name) {
    size_t i;
    for (i = 0; i < e->func_count; i++) {
        if (strcmp(e->funcs[i].name, name) == 0) {
            return &e->funcs[i];
        }
    }
    return NULL;
}

static void engine_define_func(Engine *e, const Stmt *st) {
    UserFunc *f = engine_find_func(e, st->as.func.name);
    if (!f) {
        if (e->func_count == e->func_cap) {
            size_t cap = e->func_cap ? e->func_cap * 2 : 8;
            e->funcs = xrealloc(e->funcs, cap * sizeof(UserFunc));
            e->func_cap = cap;
        }
        f = &e->funcs[e->func_count++];
        f->name = st->as.func.name;
    }
    f->params = st->as.func.params;
    f->param_count = st->as.func.param_count;
    f->body = st->as.func.body;
}

static size_t named_lower_bound(const Engine *e, const char *name) {
    size_t lo = 0;
    size_t hi = e->stream_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(e->streams[mid].name, name) < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static NamedStream *named_find(Engine *e, const char *name) {
    size_t at = named_lower_bound(e, name);
    if (at < e->stream_count && strcmp(e->streams[at].name, name) == 0) {
        return &e->streams[at];
    }
    return NULL;
}

static void named_set_copy(Engine *e, const char *name,
                           const ValueArray *values) {
    ValueArray copy = value_array_copy(values);
    size_t at = named_lower_bound(e, name);
    if (at < e->stream_count && strcmp(e->streams[at].name, name) == 0) {
        value_array_free(&e->streams[at].values);
        e->streams[at].values = copy;
        return;
    }
    e->streams = xrealloc(e->streams,
                          (e->stream_count + 1) * sizeof(NamedStream));
    memmove(&e->streams[at + 1], &e->streams[at],
            (e->stream_count - at) * sizeof(NamedStream));
    e->streams[at].name = xstrdup(name);
    e->streams[at].values = copy;
    e->stream_count++;
}

static void engine_clear_current(Engine *e) {
    if (e->has_current) {
        stream_free(&e->current);
        e->has_current = false;
    }
    memset(&e->current, 0, sizeof(e->current));
}

static bool take_seq(Engine *e, const char *op, int line, ValueArray *out,
                     RillError *err) {
    if (!e->has_current) {
        rill_error_set(err, line,
                       "`%s` ต้องมีสตรีมที่ใช้งานอยู่; ประกาศด้วย `สตรีม ชื่อ = ...`",
                       op);
        return false;
    }
    if (e->current.kind == STREAM_SCALAR) {
        value_free(&e->current.scalar);
        memset(&e->current, 0, sizeof(e->current));
        e->has_current = false;
        rill_error_set(err, line,
                       "`%s` ต้องใช้สตรีม แต่ค่าปัจจุบันเป็นสเกลาร์", op);
        return false;
    }
    *out = e->current.seq;
    memset(&e->current, 0, sizeof(e->current));
    e->has_current = false;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Evaluation                                                                 */
/* ------------------------------------------------------------------------- */

typedef enum {
    FLOW_NORMAL,
    FLOW_RETURN
} FlowKind;

typedef struct {
    FlowKind kind;
    Value value;
} Flow;

static bool eval_expr(Engine *e, const Expr *expr, int line, Value *out,
                      RillError *err);
static bool exec_block(Engine *e, const StmtList *body, Flow *flow,
                       RillError *err);
static bool call_function(Engine *e, const char *name, const Value *args,
                          size_t argc, int line, Value *out, RillError *err);

static const char *op_symbol(BinOp op) {
    switch (op) {
    case BIN_ADD:
        return "+";
    case BIN_SUB:
        return "-";
    case BIN_MUL:
        return "*";
    case BIN_DIV:
        return "/";
    case BIN_REM:
        return "%";
    case BIN_EQ:
        return "==";
    case BIN_NE:
        return "!=";
    case BIN_LT:
        return "<";
    case BIN_LE:
        return "<=";
    case BIN_GT:
        return ">";
    case BIN_GE:
        return ">=";
    case BIN_AND:
        return "และ";
    case BIN_OR:
        return "หรือ";
    }
    return "?";
}

static bool eval_binary(Engine *e, BinOp op, const Expr *left,
                        const Expr *right, int line, Value *out,
                        RillError *err) {
    Value a;
    Value b;
    Value result;

    if (op == BIN_AND || op == BIN_OR) {
        bool truth;
        if (!eval_expr(e, left, line, &a, err)) {
            return false;
        }
        truth = value_truthy(&a);
        value_free(&a);
        if (op == BIN_AND && !truth) {
            *out = value_bool(0);
            return true;
        }
        if (op == BIN_OR && truth) {
            *out = value_bool(1);
            return true;
        }
        if (!eval_expr(e, right, line, &b, err)) {
            return false;
        }
        *out = value_bool(value_truthy(&b));
        value_free(&b);
        return true;
    }

    if (!eval_expr(e, left, line, &a, err)) {
        return false;
    }
    if (!eval_expr(e, right, line, &b, err)) {
        value_free(&a);
        return false;
    }

    switch (op) {
    case BIN_EQ:
        *out = value_bool(value_equal(&a, &b));
        break;
    case BIN_NE:
        *out = value_bool(!value_equal(&a, &b));
        break;
    case BIN_LT:
    case BIN_LE:
    case BIN_GT:
    case BIN_GE:
        if (a.kind != VALUE_NUM || b.kind != VALUE_NUM) {
            rill_error_set(err, line,
                           "เรียงลำดับ %s กับ %s ไม่ได้; เปรียบเทียบได้เฉพาะตัวเลข",
                           value_kind(&a), value_kind(&b));
            value_free(&a);
            value_free(&b);
            return false;
        }
        if (op == BIN_LT) {
            result = value_bool(a.as.num < b.as.num);
        } else if (op == BIN_LE) {
            result = value_bool(a.as.num <= b.as.num);
        } else if (op == BIN_GT) {
            result = value_bool(a.as.num > b.as.num);
        } else {
            result = value_bool(a.as.num >= b.as.num);
        }
        *out = result;
        break;
    case BIN_ADD:
        if (a.kind == VALUE_NUM && b.kind == VALUE_NUM) {
            *out = value_num(a.as.num + b.as.num);
        } else if (a.kind == VALUE_STR && b.kind == VALUE_STR) {
            StrBuf text;
            sb_init(&text);
            sb_puts(&text, a.as.str);
            sb_puts(&text, b.as.str);
            *out = value_str(sb_detach(&text));
        } else {
            rill_error_set(err, line, "บวก %s กับ %s ไม่ได้",
                           value_kind(&a), value_kind(&b));
            value_free(&a);
            value_free(&b);
            return false;
        }
        break;
    case BIN_SUB:
    case BIN_MUL:
    case BIN_DIV:
    case BIN_REM:
        if (a.kind != VALUE_NUM || b.kind != VALUE_NUM) {
            rill_error_set(err, line, "ใช้ `%s` กับ %s และ %s ไม่ได้",
                           op_symbol(op), value_kind(&a), value_kind(&b));
            value_free(&a);
            value_free(&b);
            return false;
        }
        if (op == BIN_SUB) {
            *out = value_num(a.as.num - b.as.num);
        } else if (op == BIN_MUL) {
            *out = value_num(a.as.num * b.as.num);
        } else if (op == BIN_DIV) {
            if (b.as.num == 0.0) {
                rill_error_set(err, line, "หารด้วยศูนย์");
                value_free(&a);
                value_free(&b);
                return false;
            }
            *out = value_num(a.as.num / b.as.num);
        } else {
            if (b.as.num == 0.0) {
                rill_error_set(err, line, "หารเอาเศษด้วยศูนย์");
                value_free(&a);
                value_free(&b);
                return false;
            }
            *out = value_num(fmod(a.as.num, b.as.num));
        }
        break;
    case BIN_AND:
    case BIN_OR:
        break;
    }
    value_free(&a);
    value_free(&b);
    return true;
}

static bool eval_expr(Engine *e, const Expr *expr, int line, Value *out,
                      RillError *err) {
    Value tmp;
    switch (expr->kind) {
    case EXPR_NUM:
        *out = value_num(expr->as.num);
        return true;
    case EXPR_STR:
        *out = value_str_copy(expr->as.str);
        return true;
    case EXPR_BOOL:
        *out = value_bool(expr->as.boolean);
        return true;
    case EXPR_VAR: {
        const Value *v = engine_lookup(e, expr->as.var);
        if (!v) {
            rill_error_set(err, line, "ไม่รู้จักตัวแปร `%s`", expr->as.var);
            return false;
        }
        *out = value_copy(v);
        return true;
    }
    case EXPR_NEG:
        if (!eval_expr(e, expr->as.unary.operand, line, &tmp, err)) {
            return false;
        }
        if (tmp.kind != VALUE_NUM) {
            rill_error_set(err, line, "ใส่เครื่องหมายลบกับ %s ไม่ได้",
                           value_kind(&tmp));
            value_free(&tmp);
            return false;
        }
        *out = value_num(-tmp.as.num);
        value_free(&tmp);
        return true;
    case EXPR_NOT:
        if (!eval_expr(e, expr->as.unary.operand, line, &tmp, err)) {
            return false;
        }
        *out = value_bool(!value_truthy(&tmp));
        value_free(&tmp);
        return true;
    case EXPR_BINARY:
        return eval_binary(e, expr->as.binary.op, expr->as.binary.left,
                           expr->as.binary.right, line, out, err);
    case EXPR_CALL: {
        ValueArray args;
        size_t i;
        bool ok;
        memset(&args, 0, sizeof(args));
        for (i = 0; i < expr->as.call.args.len; i++) {
            Value arg;
            if (!eval_expr(e, expr->as.call.args.items[i], line, &arg, err)) {
                value_array_free(&args);
                return false;
            }
            value_array_push(&args, arg);
        }
        ok = call_function(e, expr->as.call.name, args.items, args.len, line,
                           out, err);
        value_array_free(&args);
        return ok;
    }
    }
    return false;
}

static bool read_text_file(const char *path, int line, char **out,
                           RillError *err) {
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
        rill_error_set(err, line, "อ่านไฟล์ `%s` ไม่ได้: %s (os error %d)",
                       path, strerror(open_errno), open_errno);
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
        rill_error_set(err, line, "อ่านไฟล์ `%s` ไม่ได้: %s (os error %d)",
                       path, strerror(saved_errno), saved_errno);
        return false;
    }
    text_len = buf.len;
    text = sb_detach(&buf);
    if (!utf8_valid(text, text_len) ||
        memchr(text, '\0', text_len) != NULL) {
        free(text);
        rill_error_set(err, line,
                       "อ่านไฟล์ `%s` ไม่ได้: ไฟล์ไม่ใช่ข้อความ UTF-8 ที่ถูกต้อง",
                       path);
        return false;
    }
    *out = text;
    return true;
}

static bool require_one(const char *name, size_t argc, int line,
                        RillError *err) {
    if (argc == 1) {
        return true;
    }
    rill_error_set(err, line, "`%s` รับอาร์กิวเมนต์เดียวเท่านั้น", name);
    return false;
}

static bool call_function(Engine *e, const char *name, const Value *args,
                          size_t argc, int line, Value *out, RillError *err) {
    UserFunc *f;
    StmtList body;
    size_t i;
    Flow flow;
    bool ok;

    if (strcmp(name, "ข้อความ") == 0) {
        if (!require_one(name, argc, line, err)) {
            return false;
        }
        *out = value_str(value_render(&args[0], true));
        return true;
    }
    if (strcmp(name, "ความยาว") == 0) {
        if (!require_one(name, argc, line, err)) {
            return false;
        }
        if (args[0].kind == VALUE_STR) {
            *out = value_num((double)utf8_codepoint_count(
                args[0].as.str, strlen(args[0].as.str)));
            return true;
        }
        if (args[0].kind == VALUE_LIST) {
            *out = value_num((double)args[0].as.list.len);
            return true;
        }
        rill_error_set(err, line, "ความยาว() ไม่รับค่า %s",
                       value_kind(&args[0]));
        return false;
    }
    if (strcmp(name, "สัมบูรณ์") == 0) {
        if (!require_one(name, argc, line, err)) {
            return false;
        }
        if (args[0].kind != VALUE_NUM) {
            rill_error_set(err, line, "สัมบูรณ์() ไม่รับค่า %s",
                           value_kind(&args[0]));
            return false;
        }
        *out = value_num(fabs(args[0].as.num));
        return true;
    }
    if (strcmp(name, "อ่านไฟล์") == 0) {
        char *text;
        if (!require_one(name, argc, line, err)) {
            return false;
        }
        if (args[0].kind != VALUE_STR) {
            rill_error_set(err, line,
                           "อ่านไฟล์() ต้องใช้พาธสตริง ไม่ใช่ %s",
                           value_kind(&args[0]));
            return false;
        }
        if (!read_text_file(args[0].as.str, line, &text, err)) {
            return false;
        }
        *out = value_str(text);
        return true;
    }

    f = engine_find_func(e, name);
    if (!f) {
        rill_error_set(err, line, "ไม่รู้จักฟังก์ชัน `%s`", name);
        return false;
    }
    if (argc != f->param_count) {
        rill_error_set(err, line,
                       "ฟังก์ชัน `%s` รับ %zu อาร์กิวเมนต์ แต่ได้รับ %zu",
                       name, f->param_count, argc);
        return false;
    }
    if (e->call_depth >= MAX_CALL_DEPTH) {
        rill_error_set(err, line,
                       "เรียกฟังก์ชันซ้อนลึกเกิน %d ชั้น; ตรวจสอบการเรียกซ้ำ",
                       MAX_CALL_DEPTH);
        return false;
    }
    engine_push_scope(e);
    for (i = 0; i < f->param_count; i++) {
        scope_define(&e->scopes[e->scope_count - 1], f->params[i],
                     value_copy(&args[i]));
    }
    body = f->body;
    e->call_depth++;
    ok = exec_block(e, &body, &flow, err);
    e->call_depth--;
    engine_pop_scope(e);
    if (!ok) {
        return false;
    }
    if (flow.kind == FLOW_RETURN) {
        *out = flow.value;
    } else {
        *out = value_num(0);
    }
    return true;
}

static bool eval_size(Engine *e, const Expr *expr, const char *cmd, int line,
                      double *out, RillError *err) {
    Value v;
    if (!eval_expr(e, expr, line, &v, err)) {
        return false;
    }
    if (v.kind == VALUE_NUM) {
        double n = v.as.num;
        value_free(&v);
        if (!isfinite(n) || trunc(n) != n || n < 1.0) {
            rill_error_set(err, line,
                           "ขนาดของ %s ต้องเป็นจำนวนเต็มบวก", cmd);
            return false;
        }
        *out = n;
        return true;
    }
    rill_error_set(err, line, "ขนาดของ %s ต้องเป็นตัวเลข ไม่ใช่ %s", cmd,
                   value_kind(&v));
    value_free(&v);
    return false;
}

typedef enum {
    AGG_SUM,
    AGG_MEAN,
    AGG_MIN,
    AGG_MAX
} Agg;

static const char *agg_name(Agg a) {
    switch (a) {
    case AGG_SUM:
        return "รวม";
    case AGG_MEAN:
        return "เฉลี่ย";
    case AGG_MIN:
        return "ต่ำสุด";
    case AGG_MAX:
        return "สูงสุด";
    }
    return "";
}

static bool agg_apply(Agg agg, const Value *items, size_t len, int line,
                      double *out, RillError *err) {
    size_t i;
    double total = 0.0;
    double best = 0.0;
    int has_best = 0;

    if (agg != AGG_SUM && len == 0) {
        rill_error_set(err, line, "คำนวณ %s จากสตรีมว่างไม่ได้",
                       agg_name(agg));
        return false;
    }
    for (i = 0; i < len; i++) {
        double n;
        if (items[i].kind != VALUE_NUM) {
            rill_error_set(err, line, "`%s` ต้องใช้ตัวเลข แต่พบ %s",
                           agg_name(agg), value_kind(&items[i]));
            return false;
        }
        n = items[i].as.num;
        total += n;
        if (!has_best) {
            best = n;
            has_best = 1;
        } else if (agg == AGG_MIN) {
            best = fmin(best, n);
        } else if (agg == AGG_MAX) {
            best = fmax(best, n);
        }
    }
    if (agg == AGG_SUM) {
        *out = total;
    } else if (agg == AGG_MEAN) {
        *out = total / (double)len;
    } else {
        *out = has_best ? best : 0.0;
    }
    return true;
}

static bool do_aggregate(Engine *e, Agg agg, int line, RillError *err) {
    const char *name = agg_name(agg);
    ValueArray items;
    bool any_windows = false;
    bool all_windows;
    size_t i;

    if (!take_seq(e, name, line, &items, err)) {
        return false;
    }
    all_windows = items.len > 0;
    for (i = 0; i < items.len; i++) {
        if (items.items[i].kind == VALUE_LIST) {
            any_windows = true;
        } else {
            all_windows = false;
        }
    }
    if (all_windows) {
        ValueArray out;
        memset(&out, 0, sizeof(out));
        for (i = 0; i < items.len; i++) {
            double n;
            if (!agg_apply(agg, items.items[i].as.list.items,
                           items.items[i].as.list.len, line, &n, err)) {
                value_array_free(&out);
                value_array_free(&items);
                return false;
            }
            value_array_push(&out, value_num(n));
        }
        value_array_free(&items);
        e->current = stream_seq(out);
        e->has_current = true;
        return true;
    }
    if (any_windows) {
        rill_error_set(err, line,
                       "`%s` ใช้กับสตรีมที่ผสมหน้าต่างกับสเกลาร์ไม่ได้", name);
        value_array_free(&items);
        return false;
    }
    {
        double n;
        if (!agg_apply(agg, items.items, items.len, line, &n, err)) {
            value_array_free(&items);
            return false;
        }
        value_array_free(&items);
        e->current = stream_scalar(value_num(n));
        e->has_current = true;
        return true;
    }
}

static bool exec_while(Engine *e, const Stmt *st, Flow *flow, RillError *err) {
    for (;;) {
        Value cond;
        Flow body_flow;
        if (!eval_expr(e, st->as.whiles.cond, st->line, &cond, err)) {
            return false;
        }
        if (!value_truthy(&cond)) {
            value_free(&cond);
            break;
        }
        value_free(&cond);
        if (e->loop_steps >= MAX_LOOP_STEPS) {
            rill_error_set(err, st->line,
                           "ลูป `ขณะ` ทำงานเกิน %llu รอบ; ตรวจสอบให้เงื่อนไขสิ้นสุด",
                           MAX_LOOP_STEPS);
            return false;
        }
        if (!exec_block(e, &st->as.whiles.body, &body_flow, err)) {
            return false;
        }
        e->loop_steps++;
        if (body_flow.kind == FLOW_RETURN) {
            *flow = body_flow;
            return true;
        }
    }
    *flow = (Flow){FLOW_NORMAL, value_num(0)};
    return true;
}

static bool exec_stmt(Engine *e, const Stmt *st, Flow *flow,
                      RillError *err) {
    *flow = (Flow){FLOW_NORMAL, value_num(0)};
    switch (st->kind) {
    case STMT_STREAM: {
        ValueArray values;
        size_t i;
        memset(&values, 0, sizeof(values));
        for (i = 0; i < st->as.stream.items.len; i++) {
            Value v;
            if (!eval_expr(e, st->as.stream.items.items[i], st->line, &v,
                           err)) {
                value_array_free(&values);
                return false;
            }
            value_array_push(&values, v);
        }
        named_set_copy(e, st->as.stream.name, &values);
        engine_clear_current(e);
        e->current = stream_seq(values);
        e->has_current = true;
        return true;
    }
    case STMT_LET: {
        Value v;
        if (!eval_expr(e, st->as.set.value, st->line, &v, err)) {
            return false;
        }
        engine_declare(e, st->as.set.name, v);
        return true;
    }
    case STMT_ASSIGN: {
        Value v;
        if (!eval_expr(e, st->as.set.value, st->line, &v, err)) {
            return false;
        }
        return engine_assign(e, st->as.set.name, v, st->line, err);
    }
    case STMT_IF: {
        Value cond;
        bool truth;
        Flow branch;
        if (!eval_expr(e, st->as.ifs.cond, st->line, &cond, err)) {
            return false;
        }
        truth = value_truthy(&cond);
        value_free(&cond);
        if (!exec_block(e, truth ? &st->as.ifs.then_body
                                 : &st->as.ifs.else_body,
                        &branch, err)) {
            return false;
        }
        *flow = branch;
        return true;
    }
    case STMT_WHILE:
        return exec_while(e, st, flow, err);
    case STMT_FUNC:
        engine_define_func(e, st);
        return true;
    case STMT_RETURN: {
        Value v;
        if (st->as.ret.has_value) {
            if (!eval_expr(e, st->as.ret.value, st->line, &v, err)) {
                return false;
            }
        } else {
            v = value_num(0);
        }
        *flow = (Flow){FLOW_RETURN, v};
        return true;
    }
    case STMT_PRINT_EXPR: {
        Value v;
        char *text;
        if (!eval_expr(e, st->as.print_expr.value, st->line, &v, err)) {
            return false;
        }
        text = value_render(&v, true);
        sb_puts(&e->out, text);
        sb_putc(&e->out, '\n');
        free(text);
        value_free(&v);
        return true;
    }
    case STMT_FROM: {
        NamedStream *ns = named_find(e, st->as.from.name);
        ValueArray copy;
        if (!ns) {
            rill_error_set(err, st->line,
                           "ไม่พบสตรีม `%s` ที่ประกาศไว้", st->as.from.name);
            return false;
        }
        copy = value_array_copy(&ns->values);
        engine_clear_current(e);
        e->current = stream_seq(copy);
        e->has_current = true;
        return true;
    }
    case STMT_MAP:
    case STMT_FILTER: {
        bool mapping = st->kind == STMT_MAP;
        const char *op = mapping ? "แปลง" : "กรอง";
        ValueArray items;
        ValueArray out;
        size_t i;
        if (!take_seq(e, op, st->line, &items, err)) {
            return false;
        }
        memset(&out, 0, sizeof(out));
        for (i = 0; i < items.len; i++) {
            Value v;
            engine_push_scope(e);
            scope_define(&e->scopes[e->scope_count - 1], "ค่า",
                         value_copy(&items.items[i]));
            scope_define(&e->scopes[e->scope_count - 1], "ดัชนี",
                         value_num((double)i));
            if (st->as.map_filter.binder) {
                scope_define(&e->scopes[e->scope_count - 1],
                             st->as.map_filter.binder,
                             value_copy(&items.items[i]));
            }
            if (!eval_expr(e, st->as.map_filter.body, st->line, &v, err)) {
                engine_pop_scope(e);
                value_array_free(&out);
                value_array_free(&items);
                return false;
            }
            engine_pop_scope(e);
            if (mapping) {
                value_array_push(&out, v);
            } else {
                bool keep = value_truthy(&v);
                value_free(&v);
                if (keep) {
                    value_array_push(&out, value_copy(&items.items[i]));
                }
            }
        }
        value_array_free(&items);
        e->current = stream_seq(out);
        e->has_current = true;
        return true;
    }
    case STMT_WINDOW: {
        double nd;
        ValueArray items;
        ValueArray out;
        size_t i;
        if (!eval_size(e, st->as.sized.size, "หน้าต่าง", st->line, &nd, err)) {
            return false;
        }
        if (!take_seq(e, "หน้าต่าง", st->line, &items, err)) {
            return false;
        }
        memset(&out, 0, sizeof(out));
        if (nd <= (double)items.len) {
            size_t n = (size_t)nd;
            for (i = 0; i + n <= items.len; i++) {
                ValueArray window;
                size_t j;
                memset(&window, 0, sizeof(window));
                for (j = 0; j < n; j++) {
                    value_array_push(&window, value_copy(&items.items[i + j]));
                }
                value_array_push(&out, value_list(window));
            }
        }
        value_array_free(&items);
        e->current = stream_seq(out);
        e->has_current = true;
        return true;
    }
    case STMT_CHUNK: {
        double nd;
        ValueArray items;
        ValueArray out;
        size_t i;
        if (!eval_size(e, st->as.sized.size, "ก้อน", st->line, &nd, err)) {
            return false;
        }
        if (!take_seq(e, "ก้อน", st->line, &items, err)) {
            return false;
        }
        memset(&out, 0, sizeof(out));
        if (items.len > 0) {
            if (nd >= (double)items.len) {
                ValueArray chunk = value_array_copy(&items);
                value_array_push(&out, value_list(chunk));
            } else {
                size_t n = (size_t)nd;
                for (i = 0; i < items.len; i += n) {
                    ValueArray chunk;
                    size_t j;
                    size_t end = i + n < items.len ? i + n : items.len;
                    memset(&chunk, 0, sizeof(chunk));
                    for (j = i; j < end; j++) {
                        value_array_push(&chunk,
                                         value_copy(&items.items[j]));
                    }
                    value_array_push(&out, value_list(chunk));
                }
            }
        }
        value_array_free(&items);
        e->current = stream_seq(out);
        e->has_current = true;
        return true;
    }
    case STMT_SUM:
        return do_aggregate(e, AGG_SUM, st->line, err);
    case STMT_MEAN:
        return do_aggregate(e, AGG_MEAN, st->line, err);
    case STMT_MIN:
        return do_aggregate(e, AGG_MIN, st->line, err);
    case STMT_MAX:
        return do_aggregate(e, AGG_MAX, st->line, err);
    case STMT_COUNT: {
        ValueArray items;
        size_t n;
        if (!take_seq(e, "นับ", st->line, &items, err)) {
            return false;
        }
        n = items.len;
        value_array_free(&items);
        e->current = stream_scalar(value_num((double)n));
        e->has_current = true;
        return true;
    }
    case STMT_COLLECT:
        if (!e->has_current) {
            rill_error_set(err, st->line,
                           "`รวบรวม` ต้องมีสตรีมที่ใช้งานอยู่; ประกาศด้วย `สตรีม ชื่อ = ...`");
            return false;
        }
        if (e->current.kind == STREAM_SEQ) {
            ValueArray items = e->current.seq;
            memset(&e->current, 0, sizeof(e->current));
            e->current = stream_scalar(value_list(items));
        } else {
            Value v = e->current.scalar;
            ValueArray one;
            memset(&one, 0, sizeof(one));
            value_array_push(&one, v);
            memset(&e->current, 0, sizeof(e->current));
            e->current = stream_scalar(value_list(one));
        }
        e->has_current = true;
        return true;
    case STMT_PRINT:
        if (!e->has_current) {
            rill_error_set(err, st->line,
                           "`แสดง` ต้องมีสตรีมที่ใช้งานอยู่; ประกาศด้วย `สตรีม ชื่อ = ...`");
            return false;
        }
        if (e->current.kind == STREAM_SCALAR) {
            char *text = value_render(&e->current.scalar, true);
            sb_puts(&e->out, text);
            sb_putc(&e->out, '\n');
            free(text);
        } else {
            size_t i;
            for (i = 0; i < e->current.seq.len; i++) {
                char *text = value_render(&e->current.seq.items[i], true);
                sb_puts(&e->out, text);
                sb_putc(&e->out, '\n');
                free(text);
            }
        }
        return true;
    }
    return false;
}

static bool exec_block(Engine *e, const StmtList *body, Flow *flow,
                       RillError *err) {
    size_t i;
    *flow = (Flow){FLOW_NORMAL, value_num(0)};
    for (i = 0; i < body->len; i++) {
        Flow one;
        if (!exec_stmt(e, body->items[i], &one, err)) {
            return false;
        }
        if (one.kind == FLOW_RETURN) {
            *flow = one;
            return true;
        }
    }
    return true;
}

static void engine_to_outcome(Engine *e, Outcome *out) {
    size_t i;
    memset(out, 0, sizeof(*out));
    out->output = sb_detach(&e->out);
    out->has_current = e->has_current;
    if (e->has_current) {
        out->current = e->current;
        e->has_current = false;
        memset(&e->current, 0, sizeof(e->current));
    }
    out->stream_count = e->stream_count;
    if (e->stream_count) {
        out->streams = xcalloc(e->stream_count, sizeof(NamedStreamSummary));
        for (i = 0; i < e->stream_count; i++) {
            out->streams[i].name = xstrdup(e->streams[i].name);
            out->streams[i].len = e->streams[i].values.len;
        }
    }
}

bool rill_execute(const char *src, Outcome *out, RillError *err) {
    Arena arena;
    StmtList program;
    Engine engine;
    RillError parse_err;
    size_t i;

    memset(out, 0, sizeof(*out));
    memset(&parse_err, 0, sizeof(parse_err));
    arena_init(&arena);
    if (!parse_program(src, &arena, &program, &parse_err)) {
        if (err) {
            *err = parse_err;
        }
        arena_free(&arena);
        return false;
    }
    engine_init(&engine);
    for (i = 0; i < program.len; i++) {
        Flow flow;
        if (!exec_stmt(&engine, program.items[i], &flow, err)) {
            engine_destroy(&engine);
            arena_free(&arena);
            return false;
        }
        if (flow.kind == FLOW_RETURN) {
            if (err) {
                rill_error_set(err, program.items[i]->line,
                               "`คืน` ใช้ได้เฉพาะภายในฟังก์ชัน");
            }
            value_free(&flow.value);
            engine_destroy(&engine);
            arena_free(&arena);
            return false;
        }
    }
    engine_to_outcome(&engine, out);
    engine_destroy(&engine);
    arena_free(&arena);
    return true;
}
