#include "frontend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CP_EOF UINT32_MAX

/* ------------------------------------------------------------------------- */
/* Lexer                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    Token *items;
    size_t len;
    size_t cap;
    Arena *arena;
} TokenVec;

static void token_vec_push(TokenVec *v, Token tok) {
    if (v->len == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 32;
        Token *items = arena_alloc(v->arena, cap * sizeof(Token));
        if (v->len) {
            memcpy(items, v->items, v->len * sizeof(Token));
        }
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = tok;
}

static bool is_ident_start_cp(uint32_t cp) {
    return cp == '_' || unicode_is_alpha(cp);
}

static bool is_ident_continue_cp(uint32_t cp) {
    return cp == '_' || unicode_is_alnum(cp) || utf8_is_combining(cp);
}

typedef struct {
    uint32_t *cps;
    size_t len;
    size_t pos;
    int line;
    Arena *arena;
    TokenVec *out;
    RillError *err;
} Lexer;

static uint32_t lexer_peek(const Lexer *lx) {
    return lx->pos < lx->len ? lx->cps[lx->pos] : CP_EOF;
}

static uint32_t lexer_bump(Lexer *lx) {
    uint32_t cp;
    if (lx->pos >= lx->len) {
        return CP_EOF;
    }
    cp = lx->cps[lx->pos++];
    if (cp == '\n') {
        lx->line++;
    }
    return cp;
}

static void sb_put_cp(StrBuf *b, uint32_t cp) {
    char bytes[4];
    size_t n = utf8_encode(cp, bytes);
    sb_putn(b, bytes, n);
}

static bool lex_unknown(Lexer *lx, uint32_t cp, int line) {
    char bytes[8];
    if (cp == 0) {
        rill_error_set(lx->err, line, "อักขระ `\\0` ไม่รู้จัก");
    } else {
        size_t n = utf8_encode(cp, bytes);
        bytes[n] = '\0';
        rill_error_set(lx->err, line, "อักขระ `%s` ไม่รู้จัก", bytes);
    }
    return false;
}

static bool lex_source(const char *src, Arena *arena, TokenVec *out,
                       RillError *err) {
    size_t src_len = strlen(src);
    uint32_t *cps = arena_alloc(arena, (src_len + 1) * sizeof(uint32_t));
    size_t i = 0;
    size_t cps_len = 0;
    Lexer lx;
    uint32_t cp;

    while (i < src_len) {
        uint32_t decoded;
        size_t used = utf8_decode_one(src + i, src_len - i, &decoded);
        cps[cps_len++] = decoded;
        i += used;
    }
    lx.cps = cps;
    lx.len = cps_len;
    lx.pos = 0;
    lx.line = 1;
    lx.arena = arena;
    lx.out = out;
    lx.err = err;

    for (;;) {
        Token tok;
        memset(&tok, 0, sizeof(tok));
        cp = lexer_peek(&lx);
        if (cp == CP_EOF) {
            tok.kind = TOK_EOF;
            tok.line = lx.line;
            token_vec_push(out, tok);
            return true;
        }
        if (cp == ' ' || cp == '\t' || cp == '\r') {
            lexer_bump(&lx);
            continue;
        }
        if (cp == '\n') {
            tok.line = lx.line;
            lexer_bump(&lx);
            tok.kind = TOK_NEWLINE;
            token_vec_push(out, tok);
            continue;
        }
        if (cp == '#') {
            while (lexer_peek(&lx) != CP_EOF && lexer_peek(&lx) != '\n') {
                lexer_bump(&lx);
            }
            continue;
        }
        if (cp >= '0' && cp <= '9') {
            StrBuf number;
            char *end = NULL;
            tok.line = lx.line;
            tok.kind = TOK_NUM;
            sb_init(&number);
            while (lexer_peek(&lx) >= '0' && lexer_peek(&lx) <= '9') {
                sb_putc(&number, (char)lexer_bump(&lx));
            }
            if (lexer_peek(&lx) == '.') {
                int any = 0;
                sb_putc(&number, '.');
                lexer_bump(&lx);
                while (lexer_peek(&lx) >= '0' && lexer_peek(&lx) <= '9') {
                    sb_putc(&number, (char)lexer_bump(&lx));
                    any = 1;
                }
                if (!any) {
                    sb_free(&number);
                    rill_error_set(err, tok.line, "รูปแบบตัวเลขไม่ถูกต้อง");
                    return false;
                }
            }
            errno = 0;
            tok.num = strtod(number.data, &end);
            if (end == number.data || *end != '\0') {
                sb_free(&number);
                rill_error_set(err, tok.line, "รูปแบบตัวเลขไม่ถูกต้อง");
                return false;
            }
            sb_free(&number);
            token_vec_push(out, tok);
            continue;
        }
        if (cp == '"') {
            StrBuf text;
            int start_line = lx.line;
            tok.line = start_line;
            tok.kind = TOK_STR;
            sb_init(&text);
            lexer_bump(&lx);
            for (;;) {
                uint32_t ch = lexer_bump(&lx);
                if (ch == CP_EOF) {
                    sb_free(&text);
                    rill_error_set(err, start_line,
                                   "สตริงไม่ถูกปิดด้วยเครื่องหมายคำพูด");
                    return false;
                }
                if (ch == '"') {
                    break;
                }
                if (ch == '\\') {
                    uint32_t esc = lexer_bump(&lx);
                    if (esc == CP_EOF) {
                        sb_free(&text);
                        rill_error_set(err, start_line,
                                       "สตริงไม่ถูกปิดด้วยเครื่องหมายคำพูด");
                        return false;
                    }
                    switch (esc) {
                    case 'n':
                        sb_putc(&text, '\n');
                        break;
                    case 't':
                        sb_putc(&text, '\t');
                        break;
                    case 'r':
                        sb_putc(&text, '\r');
                        break;
                    case '\\':
                        sb_putc(&text, '\\');
                        break;
                    case '"':
                        sb_putc(&text, '"');
                        break;
                    default:
                        sb_putc(&text, '\\');
                        sb_put_cp(&text, esc);
                        break;
                    }
                } else {
                    sb_put_cp(&text, ch);
                }
            }
            tok.text = arena_strdup(arena, text.data ? text.data : "");
            sb_free(&text);
            token_vec_push(out, tok);
            continue;
        }
        if (is_ident_start_cp(cp)) {
            StrBuf text;
            tok.line = lx.line;
            tok.kind = TOK_IDENT;
            sb_init(&text);
            while (is_ident_continue_cp(lexer_peek(&lx))) {
                sb_put_cp(&text, lexer_bump(&lx));
            }
            tok.text = arena_strdup(arena, text.data ? text.data : "");
            sb_free(&text);
            token_vec_push(out, tok);
            continue;
        }
        {
            uint32_t start_line = (uint32_t)lx.line;
            tok.line = lx.line;
            lexer_bump(&lx);
            switch (cp) {
            case '+':
                tok.kind = TOK_PLUS;
                break;
            case '-':
                tok.kind = TOK_MINUS;
                break;
            case '*':
                tok.kind = TOK_STAR;
                break;
            case '/':
                tok.kind = TOK_SLASH;
                break;
            case '%':
                tok.kind = TOK_PERCENT;
                break;
            case '(':
                tok.kind = TOK_LPAREN;
                break;
            case ')':
                tok.kind = TOK_RPAREN;
                break;
            case ',':
                tok.kind = TOK_COMMA;
                break;
            case '=':
                if (lexer_peek(&lx) == '=') {
                    lexer_bump(&lx);
                    tok.kind = TOK_EQ;
                } else if (lexer_peek(&lx) == '>') {
                    lexer_bump(&lx);
                    tok.kind = TOK_ARROW;
                } else {
                    tok.kind = TOK_ASSIGN;
                }
                break;
            case '!':
                if (lexer_peek(&lx) == '=') {
                    lexer_bump(&lx);
                    tok.kind = TOK_NE;
                } else {
                    rill_error_set(err, (int)start_line,
                                   "อักขระ `!` ไม่รู้จัก (ใช้ `ไม่` แทน)");
                    return false;
                }
                break;
            case '<':
                if (lexer_peek(&lx) == '=') {
                    lexer_bump(&lx);
                    tok.kind = TOK_LE;
                } else {
                    tok.kind = TOK_LT;
                }
                break;
            case '>':
                if (lexer_peek(&lx) == '=') {
                    lexer_bump(&lx);
                    tok.kind = TOK_GE;
                } else {
                    tok.kind = TOK_GT;
                }
                break;
            default:
                return lex_unknown(&lx, cp, (int)start_line);
            }
            token_vec_push(out, tok);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Parser                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    Token *tokens;
    size_t count;
    size_t pos;
    Arena *arena;
    RillError *err;
} Parser;

static Token *pcur(Parser *p) {
    return &p->tokens[p->pos < p->count ? p->pos : p->count - 1];
}

static Token *pat(Parser *p, size_t off) {
    size_t at = p->pos + off;
    if (at >= p->count) {
        at = p->count - 1;
    }
    return &p->tokens[at];
}

static void padvance(Parser *p) {
    if (p->pos + 1 < p->count) {
        p->pos++;
    }
}

static bool p_is(Parser *p, TokKind kind) {
    return pcur(p)->kind == kind;
}

static bool p_is_kw(Parser *p, const char *kw) {
    Token *t = pcur(p);
    return t->kind == TOK_IDENT && strcmp(t->text, kw) == 0;
}

static bool p_eat(Parser *p, TokKind kind) {
    if (p_is(p, kind)) {
        padvance(p);
        return true;
    }
    return false;
}

static bool p_expect(Parser *p, TokKind kind, const char *what) {
    if (p_is(p, kind)) {
        padvance(p);
        return true;
    }
    rill_error_set(p->err, pcur(p)->line, "ต้องพบ %s", what);
    return false;
}

static char *p_expect_ident(Parser *p, const char *what) {
    Token *t = pcur(p);
    if (t->kind == TOK_IDENT) {
        padvance(p);
        return t->text;
    }
    rill_error_set(p->err, t->line, "ต้องพบ %s", what);
    return NULL;
}

static void expr_list_push(Arena *arena, ExprList *list, Expr *expr) {
    if (list->len == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 4;
        Expr **items = arena_alloc(arena, cap * sizeof(Expr *));
        if (list->len) {
            memcpy(items, list->items, list->len * sizeof(Expr *));
        }
        list->items = items;
        list->cap = cap;
    }
    list->items[list->len++] = expr;
}

static void stmt_list_push(Arena *arena, StmtList *list, Stmt *stmt) {
    if (list->len == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 4;
        Stmt **items = arena_alloc(arena, cap * sizeof(Stmt *));
        if (list->len) {
            memcpy(items, list->items, list->len * sizeof(Stmt *));
        }
        list->items = items;
        list->cap = cap;
    }
    list->items[list->len++] = stmt;
}

static Expr *parse_expr(Parser *p);
static Stmt *parse_statement(Parser *p);

static Expr *new_unary(Parser *p, ExprKind kind, Expr *operand) {
    Expr *e = arena_alloc(p->arena, sizeof(Expr));
    e->kind = kind;
    e->as.unary.operand = operand;
    return e;
}

static Expr *new_binary(Parser *p, BinOp op, Expr *left, Expr *right) {
    Expr *e = arena_alloc(p->arena, sizeof(Expr));
    e->kind = EXPR_BINARY;
    e->as.binary.op = op;
    e->as.binary.left = left;
    e->as.binary.right = right;
    return e;
}

static Expr *parse_primary(Parser *p) {
    Token *t = pcur(p);
    Expr *e;

    if (t->kind == TOK_NUM) {
        e = arena_alloc(p->arena, sizeof(Expr));
        e->kind = EXPR_NUM;
        e->as.num = t->num;
        padvance(p);
        return e;
    }
    if (t->kind == TOK_STR) {
        e = arena_alloc(p->arena, sizeof(Expr));
        e->kind = EXPR_STR;
        e->as.str = t->text;
        padvance(p);
        return e;
    }
    if (t->kind == TOK_IDENT) {
        char *name = t->text;
        padvance(p);
        if (strcmp(name, "จริง") == 0) {
            e = arena_alloc(p->arena, sizeof(Expr));
            e->kind = EXPR_BOOL;
            e->as.boolean = 1;
            return e;
        }
        if (strcmp(name, "เท็จ") == 0) {
            e = arena_alloc(p->arena, sizeof(Expr));
            e->kind = EXPR_BOOL;
            e->as.boolean = 0;
            return e;
        }
        if (p_eat(p, TOK_LPAREN)) {
            ExprList args;
            memset(&args, 0, sizeof(args));
            if (!p_eat(p, TOK_RPAREN)) {
                Expr *arg = parse_expr(p);
                if (!arg) {
                    return NULL;
                }
                expr_list_push(p->arena, &args, arg);
                while (p_eat(p, TOK_COMMA)) {
                    arg = parse_expr(p);
                    if (!arg) {
                        return NULL;
                    }
                    expr_list_push(p->arena, &args, arg);
                }
                if (!p_expect(p, TOK_RPAREN, "`)` หลังอาร์กิวเมนต์")) {
                    return NULL;
                }
            }
            e = arena_alloc(p->arena, sizeof(Expr));
            e->kind = EXPR_CALL;
            e->as.call.name = name;
            e->as.call.args = args;
            return e;
        }
        e = arena_alloc(p->arena, sizeof(Expr));
        e->kind = EXPR_VAR;
        e->as.var = name;
        return e;
    }
    if (p_eat(p, TOK_LPAREN)) {
        e = parse_expr(p);
        if (!e) {
            return NULL;
        }
        if (!p_expect(p, TOK_RPAREN, "`)`")) {
            return NULL;
        }
        return e;
    }
    rill_error_set(p->err, pcur(p)->line, "ต้องระบุค่า");
    return NULL;
}

static Expr *parse_unary(Parser *p) {
    if (p_is_kw(p, "ไม่")) {
        padvance(p);
        {
            Expr *operand = parse_unary(p);
            return operand ? new_unary(p, EXPR_NOT, operand) : NULL;
        }
    }
    if (p_eat(p, TOK_MINUS)) {
        Expr *operand = parse_unary(p);
        return operand ? new_unary(p, EXPR_NEG, operand) : NULL;
    }
    return parse_primary(p);
}

static Expr *parse_mul(Parser *p) {
    Expr *e = parse_unary(p);
    if (!e) {
        return NULL;
    }
    for (;;) {
        BinOp op;
        Expr *r;
        if (p_is(p, TOK_STAR)) {
            op = BIN_MUL;
        } else if (p_is(p, TOK_SLASH)) {
            op = BIN_DIV;
        } else if (p_is(p, TOK_PERCENT)) {
            op = BIN_REM;
        } else {
            break;
        }
        padvance(p);
        r = parse_unary(p);
        if (!r) {
            return NULL;
        }
        e = new_binary(p, op, e, r);
    }
    return e;
}

static Expr *parse_add(Parser *p) {
    Expr *e = parse_mul(p);
    if (!e) {
        return NULL;
    }
    for (;;) {
        BinOp op;
        Expr *r;
        if (p_is(p, TOK_PLUS)) {
            op = BIN_ADD;
        } else if (p_is(p, TOK_MINUS)) {
            op = BIN_SUB;
        } else {
            break;
        }
        padvance(p);
        r = parse_mul(p);
        if (!r) {
            return NULL;
        }
        e = new_binary(p, op, e, r);
    }
    return e;
}

static Expr *parse_cmp(Parser *p) {
    Expr *e = parse_add(p);
    BinOp op;
    bool has_op = true;
    Expr *r;

    if (!e) {
        return NULL;
    }
    switch (pcur(p)->kind) {
    case TOK_EQ:
        op = BIN_EQ;
        break;
    case TOK_NE:
        op = BIN_NE;
        break;
    case TOK_LT:
        op = BIN_LT;
        break;
    case TOK_LE:
        op = BIN_LE;
        break;
    case TOK_GT:
        op = BIN_GT;
        break;
    case TOK_GE:
        op = BIN_GE;
        break;
    default:
        has_op = false;
        op = BIN_EQ;
        break;
    }
    if (!has_op) {
        return e;
    }
    padvance(p);
    r = parse_add(p);
    if (!r) {
        return NULL;
    }
    return new_binary(p, op, e, r);
}

static Expr *parse_not(Parser *p) {
    if (p_is_kw(p, "ไม่")) {
        padvance(p);
        {
            Expr *operand = parse_not(p);
            return operand ? new_unary(p, EXPR_NOT, operand) : NULL;
        }
    }
    return parse_cmp(p);
}

static Expr *parse_and(Parser *p) {
    Expr *e = parse_not(p);
    if (!e) {
        return NULL;
    }
    while (p_is_kw(p, "และ")) {
        Expr *r;
        padvance(p);
        r = parse_not(p);
        if (!r) {
            return NULL;
        }
        e = new_binary(p, BIN_AND, e, r);
    }
    return e;
}

static Expr *parse_expr(Parser *p) {
    Expr *e = parse_and(p);
    if (!e) {
        return NULL;
    }
    while (p_is_kw(p, "หรือ")) {
        Expr *r;
        padvance(p);
        r = parse_and(p);
        if (!r) {
            return NULL;
        }
        e = new_binary(p, BIN_OR, e, r);
    }
    return e;
}

static bool parse_expr_list(Parser *p, ExprList *list) {
    memset(list, 0, sizeof(*list));
    if (p_is(p, TOK_NEWLINE) || p_is(p, TOK_EOF)) {
        rill_error_set(p->err, pcur(p)->line, "ต้องมีค่าอย่างน้อยหนึ่งค่า");
        return false;
    }
    {
        Expr *item = parse_expr(p);
        if (!item) {
            return false;
        }
        expr_list_push(p->arena, list, item);
    }
    while (p_eat(p, TOK_COMMA)) {
        Expr *item = parse_expr(p);
        if (!item) {
            return false;
        }
        expr_list_push(p->arena, list, item);
    }
    return true;
}

static char *parse_optional_binder(Parser *p) {
    if (pcur(p)->kind == TOK_IDENT && pat(p, 1)->kind == TOK_ARROW) {
        char *name = pcur(p)->text;
        padvance(p);
        padvance(p);
        return name;
    }
    return NULL;
}

static bool require_newline(Parser *p, const char *what) {
    if (p_is(p, TOK_NEWLINE)) {
        padvance(p);
        return true;
    }
    rill_error_set(p->err, pcur(p)->line, "ต้องขึ้นบรรทัดใหม่%s", what);
    return false;
}

static bool expect_end(Parser *p, const char *opener) {
    if (p_is_kw(p, "จบ")) {
        padvance(p);
        return true;
    }
    rill_error_set(p->err, pcur(p)->line,
                   "ต้องพบ `จบ` เพื่อปิดบล็อก `%s`", opener);
    return false;
}

static bool end_of_statement(Parser *p) {
    if (p_is(p, TOK_NEWLINE) || p_is(p, TOK_EOF)) {
        return true;
    }
    rill_error_set(p->err, pcur(p)->line, "มีโทเคนเกินมาหลังคำสั่ง");
    return false;
}

static bool parse_block(Parser *p, StmtList *out) {
    memset(out, 0, sizeof(*out));
    for (;;) {
        Stmt *st;
        while (p_is(p, TOK_NEWLINE)) {
            padvance(p);
        }
        if (p_is(p, TOK_EOF)) {
            rill_error_set(p->err, pcur(p)->line,
                           "บล็อกไม่ถูกปิดด้วย `จบ`");
            return false;
        }
        if (p_is_kw(p, "จบ") || p_is_kw(p, "ไม่เช่นนั้น")) {
            return true;
        }
        st = parse_statement(p);
        if (!st) {
            return false;
        }
        stmt_list_push(p->arena, out, st);
        if (!end_of_statement(p)) {
            return false;
        }
    }
}

static Stmt *new_stmt(Parser *p, StmtKind kind, int line) {
    Stmt *st = arena_alloc(p->arena, sizeof(Stmt));
    st->kind = kind;
    st->line = line;
    return st;
}

static Stmt *parse_statement(Parser *p) {
    Token *wt = pcur(p);
    int line = wt->line;
    char *word;

    if (wt->kind != TOK_IDENT) {
        rill_error_set(p->err, line, "ต้องเริ่มด้วยคำสั่ง");
        return NULL;
    }
    word = wt->text;
    padvance(p);

    if (strcmp(word, "สตรีม") == 0) {
        Stmt *st = new_stmt(p, STMT_STREAM, line);
        st->as.stream.name = p_expect_ident(p, "ชื่อสตรีม");
        if (!st->as.stream.name) {
            return NULL;
        }
        if (!p_expect(p, TOK_ASSIGN, "`=` หลังชื่อสตรีม")) {
            return NULL;
        }
        if (!parse_expr_list(p, &st->as.stream.items)) {
            return NULL;
        }
        return st;
    }
    if (strcmp(word, "กำหนด") == 0 || strcmp(word, "เปลี่ยน") == 0) {
        Stmt *st = new_stmt(p, strcmp(word, "กำหนด") == 0 ? STMT_LET
                                                          : STMT_ASSIGN,
                            line);
        st->as.set.name = p_expect_ident(p, "ชื่อตัวแปร");
        if (!st->as.set.name) {
            return NULL;
        }
        if (!p_expect(p, TOK_ASSIGN, "`=` หลังชื่อตัวแปร")) {
            return NULL;
        }
        st->as.set.value = parse_expr(p);
        return st->as.set.value ? st : NULL;
    }
    if (strcmp(word, "ถ้า") == 0) {
        Stmt *st = new_stmt(p, STMT_IF, line);
        st->as.ifs.cond = parse_expr(p);
        if (!st->as.ifs.cond) {
            return NULL;
        }
        if (!require_newline(p, "หลังเงื่อนไข `ถ้า`")) {
            return NULL;
        }
        if (!parse_block(p, &st->as.ifs.then_body)) {
            return NULL;
        }
        if (p_is_kw(p, "ไม่เช่นนั้น")) {
            padvance(p);
            if (!require_newline(p, "หลัง `ไม่เช่นนั้น`")) {
                return NULL;
            }
            if (!parse_block(p, &st->as.ifs.else_body)) {
                return NULL;
            }
        }
        if (!expect_end(p, "ถ้า")) {
            return NULL;
        }
        return st;
    }
    if (strcmp(word, "ขณะ") == 0) {
        Stmt *st = new_stmt(p, STMT_WHILE, line);
        st->as.whiles.cond = parse_expr(p);
        if (!st->as.whiles.cond) {
            return NULL;
        }
        if (!require_newline(p, "หลังเงื่อนไข `ขณะ`")) {
            return NULL;
        }
        if (!parse_block(p, &st->as.whiles.body)) {
            return NULL;
        }
        if (!expect_end(p, "ขณะ")) {
            return NULL;
        }
        return st;
    }
    if (strcmp(word, "ฟังก์ชัน") == 0) {
        Stmt *st = new_stmt(p, STMT_FUNC, line);
        char **params = NULL;
        size_t count = 0;
        size_t cap = 0;
        size_t j;

        st->as.func.name = p_expect_ident(p, "ชื่อฟังก์ชัน");
        if (!st->as.func.name) {
            return NULL;
        }
        if (!p_expect(p, TOK_LPAREN, "`(` หลังชื่อฟังก์ชัน")) {
            return NULL;
        }
        if (!p_eat(p, TOK_RPAREN)) {
            for (;;) {
                char *param = p_expect_ident(p, "ชื่อพารามิเตอร์");
                if (!param) {
                    return NULL;
                }
                if (count == cap) {
                    size_t new_cap = cap ? cap * 2 : 4;
                    char **new_params =
                        arena_alloc(p->arena, new_cap * sizeof(char *));
                    if (count) {
                        memcpy(new_params, params, count * sizeof(char *));
                    }
                    params = new_params;
                    cap = new_cap;
                }
                params[count++] = param;
                if (!p_eat(p, TOK_COMMA)) {
                    break;
                }
            }
            if (!p_expect(p, TOK_RPAREN, "`)` หลังพารามิเตอร์")) {
                return NULL;
            }
        }
        for (j = 0; j < count; j++) {
            size_t k;
            for (k = 0; k < j; k++) {
                if (strcmp(params[k], params[j]) == 0) {
                    rill_error_set(p->err, line,
                                   "พารามิเตอร์ `%s` ซ้ำในฟังก์ชัน `%s`",
                                   params[j], st->as.func.name);
                    return NULL;
                }
            }
        }
        st->as.func.params = params;
        st->as.func.param_count = count;
        if (!require_newline(p, "หลังชื่อฟังก์ชัน")) {
            return NULL;
        }
        if (!parse_block(p, &st->as.func.body)) {
            return NULL;
        }
        if (!expect_end(p, "ฟังก์ชัน")) {
            return NULL;
        }
        return st;
    }
    if (strcmp(word, "คืน") == 0) {
        Stmt *st = new_stmt(p, STMT_RETURN, line);
        if (!p_is(p, TOK_NEWLINE) && !p_is(p, TOK_EOF)) {
            st->as.ret.value = parse_expr(p);
            if (!st->as.ret.value) {
                return NULL;
            }
            st->as.ret.has_value = 1;
        }
        return st;
    }
    if (strcmp(word, "จาก") == 0) {
        Stmt *st = new_stmt(p, STMT_FROM, line);
        st->as.from.name = p_expect_ident(p, "ชื่อสตรีม");
        return st->as.from.name ? st : NULL;
    }
    if (strcmp(word, "แปลง") == 0 || strcmp(word, "กรอง") == 0) {
        Stmt *st = new_stmt(p, strcmp(word, "แปลง") == 0 ? STMT_MAP
                                                          : STMT_FILTER,
                            line);
        st->as.map_filter.binder = parse_optional_binder(p);
        st->as.map_filter.body = parse_expr(p);
        return st->as.map_filter.body ? st : NULL;
    }
    if (strcmp(word, "หน้าต่าง") == 0 || strcmp(word, "ก้อน") == 0) {
        Stmt *st = new_stmt(p, strcmp(word, "หน้าต่าง") == 0 ? STMT_WINDOW
                                                              : STMT_CHUNK,
                            line);
        st->as.sized.size = parse_expr(p);
        return st->as.sized.size ? st : NULL;
    }
    if (strcmp(word, "รวม") == 0) {
        return new_stmt(p, STMT_SUM, line);
    }
    if (strcmp(word, "เฉลี่ย") == 0) {
        return new_stmt(p, STMT_MEAN, line);
    }
    if (strcmp(word, "ต่ำสุด") == 0) {
        return new_stmt(p, STMT_MIN, line);
    }
    if (strcmp(word, "สูงสุด") == 0) {
        return new_stmt(p, STMT_MAX, line);
    }
    if (strcmp(word, "นับ") == 0) {
        return new_stmt(p, STMT_COUNT, line);
    }
    if (strcmp(word, "รวบรวม") == 0) {
        return new_stmt(p, STMT_COLLECT, line);
    }
    if (strcmp(word, "แสดง") == 0) {
        return new_stmt(p, STMT_PRINT, line);
    }
    if (strcmp(word, "พิมพ์") == 0) {
        Stmt *st = new_stmt(p, STMT_PRINT_EXPR, line);
        st->as.print_expr.value = parse_expr(p);
        return st->as.print_expr.value ? st : NULL;
    }
    if (strcmp(word, "และ") == 0 || strcmp(word, "หรือ") == 0 ||
        strcmp(word, "ไม่") == 0) {
        rill_error_set(p->err, line,
                       "`%s` เป็นตัวดำเนินการ ไม่ใช่คำสั่ง", word);
        return NULL;
    }
    rill_error_set(p->err, line, "ไม่รู้จักคำสั่ง `%s`", word);
    return NULL;
}

bool parse_program(const char *src, Arena *arena, StmtList *out,
                   RillError *err) {
    TokenVec tokens;
    Parser p;

    memset(&tokens, 0, sizeof(tokens));
    tokens.arena = arena;
    err->line = 0;
    err->msg[0] = '\0';
    if (!lex_source(src, arena, &tokens, err)) {
        return false;
    }
    p.tokens = tokens.items;
    p.count = tokens.len;
    p.pos = 0;
    p.arena = arena;
    p.err = err;
    memset(out, 0, sizeof(*out));

    for (;;) {
        Stmt *st;
        while (p_is(&p, TOK_NEWLINE)) {
            padvance(&p);
        }
        if (p_is(&p, TOK_EOF)) {
            break;
        }
        if (p_is_kw(&p, "จบ")) {
            rill_error_set(err, pcur(&p)->line,
                           "`จบ` ไม่มีบล็อกที่เปิดอยู่");
            return false;
        }
        if (p_is_kw(&p, "ไม่เช่นนั้น")) {
            rill_error_set(err, pcur(&p)->line,
                           "`ไม่เช่นนั้น` ต้องอยู่หลังบล็อก `ถ้า`");
            return false;
        }
        st = parse_statement(&p);
        if (!st) {
            return false;
        }
        stmt_list_push(arena, out, st);
        if (!end_of_statement(&p)) {
            return false;
        }
    }
    return true;
}
