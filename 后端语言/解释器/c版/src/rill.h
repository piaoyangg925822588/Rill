#ifndef RILL_H
#define RILL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RILL_VERSION "1.0"
#define RILL_DEFAULT_PORT 8125

/* ------------------------------------------------------------------------- */
/* Errors                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    int line;
    char msg[1024];
} RillError;

void rill_error_set(RillError *err, int line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* ------------------------------------------------------------------------- */
/* Byte strings                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *b);
void sb_free(StrBuf *b);
void sb_putc(StrBuf *b, char c);
void sb_putn(StrBuf *b, const void *data, size_t len);
void sb_puts(StrBuf *b, const char *s);
void sb_printf(StrBuf *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
char *sb_detach(StrBuf *b);

/* ------------------------------------------------------------------------- */
/* Allocation helpers and arena storage                                       */
/* ------------------------------------------------------------------------- */

void *xmalloc(size_t size);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *ptr, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t len);

typedef struct ArenaBlock ArenaBlock;
typedef struct {
    ArenaBlock *head;
} Arena;

void arena_init(Arena *a);
void *arena_alloc(Arena *a, size_t size);
char *arena_strdup(Arena *a, const char *s);
void arena_free(Arena *a);

/* ------------------------------------------------------------------------- */
/* UTF-8 / Unicode helpers                                                    */
/* ------------------------------------------------------------------------- */

void rill_locale_init(void);
size_t utf8_decode_len(const char *s, size_t len);
size_t utf8_decode_one(const char *s, size_t len, uint32_t *cp);
size_t utf8_encode(uint32_t cp, char out[4]);
size_t utf8_codepoint_count(const char *s, size_t len);
bool utf8_valid(const char *s, size_t len);
bool utf8_is_combining(uint32_t cp);
int utf8_cluster_width(uint32_t first);
bool unicode_is_alpha(uint32_t cp);
bool unicode_is_alnum(uint32_t cp);

/* ------------------------------------------------------------------------- */
/* Runtime values                                                             */
/* ------------------------------------------------------------------------- */

typedef enum {
    VALUE_NUM,
    VALUE_STR,
    VALUE_BOOL,
    VALUE_LIST
} ValueKind;

typedef struct Value Value;

typedef struct {
    Value *items;
    size_t len;
    size_t cap;
} ValueArray;

struct Value {
    ValueKind kind;
    union {
        double num;
        char *str;
        int boolean;
        ValueArray list;
    } as;
};

Value value_num(double n);
Value value_bool(int b);
Value value_str(char *owned);
Value value_str_copy(const char *s);
Value value_list(ValueArray items);
Value value_copy(const Value *v);
void value_free(Value *v);
bool value_truthy(const Value *v);
bool value_equal(const Value *a, const Value *b);
const char *value_kind(const Value *v);
char *value_render(const Value *v, bool top);
void fmt_num(char *out, size_t size, double v);

void value_array_free(ValueArray *a);
ValueArray value_array_copy(const ValueArray *a);
void value_array_push(ValueArray *a, Value v);
bool value_array_all_windows(const ValueArray *a);

typedef enum {
    STREAM_SEQ,
    STREAM_SCALAR
} StreamKind;

typedef struct {
    StreamKind kind;
    ValueArray seq;
    Value scalar;
} Stream;

Stream stream_seq(ValueArray items);
Stream stream_scalar(Value v);
Stream stream_copy(const Stream *s);
void stream_free(Stream *s);

typedef struct {
    char *name;
    size_t len;
} NamedStreamSummary;

typedef struct {
    char *output;
    Stream current;
    bool has_current;
    NamedStreamSummary *streams;
    size_t stream_count;
} Outcome;

void outcome_free(Outcome *o);

/* ------------------------------------------------------------------------- */
/* Language entry points                                                      */
/* ------------------------------------------------------------------------- */

bool rill_execute(const char *src, Outcome *out, RillError *err);

/* ------------------------------------------------------------------------- */
/* Terminal UI                                                                */
/* ------------------------------------------------------------------------- */

int tui_run(int argc, char **argv);
char *tui_ui_summary(void);

/* ------------------------------------------------------------------------- */
/* HTTP API                                                                   */
/* ------------------------------------------------------------------------- */

bool rill_http_serve(unsigned port, RillError *err);

#endif /* RILL_H */
