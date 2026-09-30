/* JTS GO Bootstrap Runtime — Value union type for dynamic typing in generated C
 *
 * This runtime allows JTS GO's dynamically-typed values (numbers, strings,
 * booleans, lists, nil) to be represented in a single C type (JtsVal).
 * Generated transpiler output uses this runtime for self-hosting.
 *
 * Compile: gcc -c jts_runtime.c -o jts_runtime.o
 * Link:    gcc main.o jts_runtime.o -lm -o program
 */
#ifndef JTS_RUNTIME_H
#define JTS_RUNTIME_H

#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

typedef enum {
    VAL_NIL,
    VAL_NUM,
    VAL_BOOL,
    VAL_STR,
    VAL_LIST,
    VAL_FUNC,
} JtsType;

typedef struct JtsVal JtsVal;

/* Forward declarations */
typedef struct JtsList JtsList;

struct JtsVal {
    JtsType type;
    union {
        double num;
        bool boolean;
        char* str;
        JtsList* list;
        void* func;
    } as;
};

struct JtsList {
    JtsVal* items;
    int len;
    int cap;
};

/* Constructors */
static inline JtsVal jts_nil(void)    { JtsVal v; v.type = VAL_NIL; v.as.num = 0; return v; }
static inline JtsVal jts_num(double n) { JtsVal v; v.type = VAL_NUM; v.as.num = n; return v; }
static inline JtsVal jts_bool(bool b)  { JtsVal v; v.type = VAL_BOOL; v.as.boolean = b; return v; }

JtsVal jts_str_new(const char* s);
JtsVal jts_list_new(void);
JtsVal jts_list_new2(JtsVal a, JtsVal b);
JtsVal jts_new_list(void);
/* List literal: jts_make_list(n, e0, e1, ... e[n-1]). n is capped at 8. */
JtsVal jts_make_list(int n, ...);

/* List operations */
void jts_list_push(JtsList* l, JtsVal v);
int  jts_list_len(JtsVal v);
JtsVal jts_list_get(JtsVal v, int i);
JtsVal jts_get(JtsVal v, int i);
void jts_list_set(JtsVal v, int i, JtsVal val);
JtsVal jts_del(JtsVal v, int i);
JtsVal jts_clear(JtsVal v);
JtsVal jts_get2(JtsVal container, JtsVal key);
void  jts_set2(JtsVal container, JtsVal key, JtsVal val);
JtsVal jts_keys(JtsVal v);
JtsVal jts_values(JtsVal v);
JtsVal jts_in(JtsVal needle, JtsVal haystack);
JtsVal jts_pop(JtsVal v);
JtsVal jts_make_list(int n, ...);

/* Arithmetic */
JtsVal jts_add(JtsVal a, JtsVal b);
JtsVal jts_sub(JtsVal a, JtsVal b);
JtsVal jts_mul(JtsVal a, JtsVal b);
JtsVal jts_div(JtsVal a, JtsVal b);
JtsVal jts_mod(JtsVal a, JtsVal b);
JtsVal jts_neg(JtsVal a);

/* Comparison */
JtsVal jts_eq(JtsVal a, JtsVal b);
JtsVal jts_neq(JtsVal a, JtsVal b);
JtsVal jts_lt(JtsVal a, JtsVal b);
JtsVal jts_lte(JtsVal a, JtsVal b);
JtsVal jts_gt(JtsVal a, JtsVal b);
JtsVal jts_gte(JtsVal a, JtsVal b);
JtsVal jts_not(JtsVal a);

/* I/O */
void jts_say(JtsVal v);
JtsVal jts_ask(JtsVal prompt);

/* Builtins */
JtsVal jts_len(JtsVal v);
JtsVal jts_type(JtsVal v);
JtsVal jts_to_str(JtsVal v);
JtsVal jts_to_num(JtsVal v);

/* Command-line arguments (argv[0] is the program, like JTS GO's args()) */
void   jts_set_args(int argc, char** argv);
JtsVal jts_args(void);

/* String methods */
JtsVal jts_substring(JtsVal s, int start, int end);
int    jts_string_len(JtsVal s);
const char* jts_cstr(JtsVal v);
JtsVal jts_find(JtsVal s, JtsVal needle);
JtsVal jts_trim(JtsVal s);
JtsVal jts_upper(JtsVal s);
JtsVal jts_lower(JtsVal s);
JtsVal jts_contains(JtsVal s, JtsVal needle);
JtsVal jts_starts_with(JtsVal s, JtsVal prefix);
JtsVal jts_ends_with(JtsVal s, JtsVal suffix);
JtsVal jts_replace(JtsVal s, JtsVal from, JtsVal to);
JtsVal jts_split(JtsVal s, JtsVal sep);
JtsVal jts_join(JtsVal list, JtsVal sep);
JtsVal jts_repeat(JtsVal s, int n);

/* File I/O */
JtsVal jts_read_file(JtsVal path);
JtsVal jts_write_file(JtsVal path, JtsVal content);

#endif /* JTS_RUNTIME_H */
