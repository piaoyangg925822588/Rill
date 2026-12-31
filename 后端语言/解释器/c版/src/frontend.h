#ifndef RILL_FRONTEND_H
#define RILL_FRONTEND_H

#include "rill.h"

typedef enum {
    TOK_NUM,
    TOK_STR,
    TOK_IDENT,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_COMMA,
    TOK_ASSIGN,
    TOK_ARROW,
    TOK_EQ,
    TOK_NE,
    TOK_LT,
    TOK_LE,
    TOK_GT,
    TOK_GE,
    TOK_NEWLINE,
    TOK_EOF
} TokKind;

typedef struct {
    TokKind kind;
    int line;
    double num;
    char *text;
} Token;

typedef enum {
    BIN_ADD,
    BIN_SUB,
    BIN_MUL,
    BIN_DIV,
    BIN_REM,
    BIN_EQ,
    BIN_NE,
    BIN_LT,
    BIN_LE,
    BIN_GT,
    BIN_GE,
    BIN_AND,
    BIN_OR
} BinOp;

typedef enum {
    EXPR_NUM,
    EXPR_STR,
    EXPR_BOOL,
    EXPR_VAR,
    EXPR_NEG,
    EXPR_NOT,
    EXPR_BINARY,
    EXPR_CALL
} ExprKind;

typedef struct Expr Expr;
typedef struct Stmt Stmt;

typedef struct {
    Expr **items;
    size_t len;
    size_t cap;
} ExprList;

typedef struct {
    Stmt **items;
    size_t len;
    size_t cap;
} StmtList;

struct Expr {
    ExprKind kind;
    union {
        double num;
        char *str;
        int boolean;
        char *var;
        struct {
            Expr *operand;
        } unary;
        struct {
            BinOp op;
            Expr *left;
            Expr *right;
        } binary;
        struct {
            char *name;
            ExprList args;
        } call;
    } as;
};

typedef enum {
    STMT_STREAM,
    STMT_LET,
    STMT_ASSIGN,
    STMT_IF,
    STMT_WHILE,
    STMT_FUNC,
    STMT_RETURN,
    STMT_PRINT_EXPR,
    STMT_FROM,
    STMT_MAP,
    STMT_FILTER,
    STMT_WINDOW,
    STMT_CHUNK,
    STMT_SUM,
    STMT_MEAN,
    STMT_MIN,
    STMT_MAX,
    STMT_COUNT,
    STMT_COLLECT,
    STMT_PRINT
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line;
    union {
        struct {
            char *name;
            ExprList items;
        } stream;
        struct {
            char *name;
            Expr *value;
        } set;
        struct {
            Expr *cond;
            StmtList then_body;
            StmtList else_body;
        } ifs;
        struct {
            Expr *cond;
            StmtList body;
        } whiles;
        struct {
            char *name;
            char **params;
            size_t param_count;
            StmtList body;
        } func;
        struct {
            int has_value;
            Expr *value;
        } ret;
        struct {
            Expr *value;
        } print_expr;
        struct {
            char *name;
        } from;
        struct {
            char *binder;
            Expr *body;
        } map_filter;
        struct {
            Expr *size;
        } sized;
    } as;
};

bool parse_program(const char *src, Arena *arena, StmtList *out,
                   RillError *err);

#endif /* RILL_FRONTEND_H */
