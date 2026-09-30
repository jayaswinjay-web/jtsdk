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
    VAL_DICT,
} JtsType;

typedef struct JtsVal JtsVal;

/* Forward declarations */
typedef struct JtsList JtsList;
typedef struct JtsDict JtsDict;

struct JtsVal {
    JtsType type;
    union {
        double num;
        bool boolean;
        char* str;
        JtsList* list;
        JtsDict* dict;
        void* func;
    } as;
};

struct JtsList {
    JtsVal* items;
    int len;
    int cap;
};

/* A dict is an insertion-ordered key/value store. Keys are compared as
   strings when a JTS GO program indexes with a string; numeric keys use
   their canonical text form so d[1] and d["1"] stay distinct. */
struct JtsDict {
    char** keys;
    JtsVal* vals;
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

/* Dict operations */
JtsVal jts_dict_new(void);
JtsVal jts_make_dict(int n, ...);   /* n key/value pairs, variadic */
JtsVal jts_dict_get(JtsVal d, JtsVal key);
void  jts_dict_set(JtsVal d, JtsVal key, JtsVal val);
JtsVal jts_dict_del(JtsVal d, JtsVal key);
int   jts_dict_len(JtsVal d);
JtsVal jts_dict_keys(JtsVal d);
JtsVal jts_dict_values(JtsVal d);
int   jts_dict_has(JtsVal d, JtsVal key);
JtsVal jts_dict_update(JtsVal d, JtsVal other);

/* Generic container access: jts_get works for lists (integer index) and
   dicts (key), so transpiled indexing does not need to know the type. */
JtsVal jts_index(JtsVal container, JtsVal key);
void  jts_index_set(JtsVal container, JtsVal key, JtsVal val);
JtsVal jts_index_del(JtsVal container, JtsVal key);
/* Normalize an iterable for a for-loop: dicts yield their keys. */
JtsVal jts_iterable(JtsVal v);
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
void  jts_show(JtsVal v);
void  jts_say(JtsVal v);
JtsVal jts_ask(JtsVal prompt);

/* Builtins */
JtsVal jts_len(JtsVal v);
JtsVal jts_type(JtsVal v);
JtsVal jts_to_str(JtsVal v);
JtsVal jts_to_num(JtsVal v);
JtsVal jts_to_int(JtsVal v);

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
