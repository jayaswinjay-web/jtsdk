/* JTS GO Bootstrap Runtime — Implementation */
#include "jts_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* --- String operations --- */
JtsVal jts_str_new(const char* s) {
    JtsVal v; v.type = VAL_STR;
    v.as.str = (char*)malloc(strlen(s) + 1);
    strcpy(v.as.str, s);
    return v;
}

static char* jts_str_dup(const char* s) {
    char* d = (char*)malloc(strlen(s) + 1);
    strcpy(d, s);
    return d;
}

/* --- Dicts --- */
/* A key is stored as text. Strings use themselves; numbers use their %g form.
   Keeping every key textual means one comparison path and no hashing. */

static const char* jts_key_text(JtsVal k) {
    if (k.type == VAL_STR) return k.as.str ? k.as.str : "";
    if (k.type == VAL_NUM) {
        static char bufs[4][40];
        static int next = 0;
        char* b = bufs[next];
        next = (next + 1) & 3;
        snprintf(b, 40, "%g", k.as.num);
        return b;
    }
    if (k.type == VAL_BOOL) return k.as.boolean ? "true" : "false";
    return "";
}

static int jts_dict_find(JtsDict* d, const char* key) {
    for (int i = 0; i < d->len; i++) {
        if (strcmp(d->keys[i], key) == 0) return i;
    }
    return -1;
}

JtsVal jts_dict_new(void) {
    JtsVal v;
    v.type = VAL_DICT;
    v.as.dict = (JtsDict*)malloc(sizeof(JtsDict));
    v.as.dict->keys = NULL;
    v.as.dict->vals = NULL;
    v.as.dict->len = 0;
    v.as.dict->cap = 0;
    return v;
}

static void jts_dict_grow(JtsDict* d) {
    if (d->len < d->cap) return;
    d->cap = d->cap ? d->cap * 2 : 8;
    d->keys = (char**)realloc(d->keys, (size_t)d->cap * sizeof(char*));
    d->vals = (JtsVal*)realloc(d->vals, (size_t)d->cap * sizeof(JtsVal));
}

void jts_dict_set(JtsVal v, JtsVal key, JtsVal val) {
    if (v.type != VAL_DICT || !v.as.dict) return;
    JtsDict* d = v.as.dict;
    const char* k = jts_key_text(key);
    int at = jts_dict_find(d, k);
    if (at >= 0) { d->vals[at] = val; return; }
    jts_dict_grow(d);
    d->keys[d->len] = jts_str_dup(k);
    d->vals[d->len] = val;
    d->len++;
}

JtsVal jts_dict_get(JtsVal v, JtsVal key) {
    if (v.type != VAL_DICT || !v.as.dict) return jts_nil();
    int at = jts_dict_find(v.as.dict, jts_key_text(key));
    return at >= 0 ? v.as.dict->vals[at] : jts_nil();
}

JtsVal jts_dict_del(JtsVal v, JtsVal key) {
    if (v.type != VAL_DICT || !v.as.dict) return jts_nil();
    JtsDict* d = v.as.dict;
    int at = jts_dict_find(d, jts_key_text(key));
    if (at < 0) return jts_nil();
    JtsVal gone = d->vals[at];
    free(d->keys[at]);
    for (int i = at; i < d->len - 1; i++) {
        d->keys[i] = d->keys[i + 1];
        d->vals[i] = d->vals[i + 1];
    }
    d->len--;
    return gone;
}

int jts_dict_len(JtsVal v) {
    return (v.type == VAL_DICT && v.as.dict) ? v.as.dict->len : 0;
}

int jts_dict_has(JtsVal v, JtsVal key) {
    if (v.type != VAL_DICT || !v.as.dict) return 0;
    return jts_dict_find(v.as.dict, jts_key_text(key)) >= 0;
}

/* Merge other into d, in place. Returns d so it can be used in an expression. */
JtsVal jts_dict_update(JtsVal d, JtsVal other) {
    if (d.type != VAL_DICT || other.type != VAL_DICT) return d;
    for (int i = 0; i < other.as.dict->len; i++) {
        jts_dict_set(d, jts_str_new(other.as.dict->keys[i]), other.as.dict->vals[i]);
    }
    return d;
}

JtsVal jts_dict_keys(JtsVal v) {    JtsVal out = jts_list_new();
    if (v.type != VAL_DICT || !v.as.dict) return out;
    for (int i = 0; i < v.as.dict->len; i++)
        jts_list_push(out.as.list, jts_str_new(v.as.dict->keys[i]));
    return out;
}

JtsVal jts_dict_values(JtsVal v) {
    JtsVal out = jts_list_new();
    if (v.type != VAL_DICT || !v.as.dict) return out;
    for (int i = 0; i < v.as.dict->len; i++)
        jts_list_push(out.as.list, v.as.dict->vals[i]);
    return out;
}

/* Dict literal: jts_make_dict(pairs, k0, v0, k1, v1, ...). */
JtsVal jts_make_dict(int pairs, ...) {
    JtsVal v = jts_dict_new();
    if (pairs > 8) pairs = 8;
    va_list ap;
    va_start(ap, pairs);
    for (int i = 0; i < pairs; i++) {
        JtsVal k = va_arg(ap, JtsVal);
        JtsVal val = va_arg(ap, JtsVal);
        jts_dict_set(v, k, val);
    }
    va_end(ap);
    return v;
}

/* Empty a list or dict in place, keeping the caller's binding valid. */
JtsVal jts_clear(JtsVal v) {
    if (v.type == VAL_LIST && v.as.list) { v.as.list->len = 0; return v; }
    if (v.type == VAL_DICT && v.as.dict) { v.as.dict->len = 0; return v; }
    return v;
}

const char* jts_cstr(JtsVal v) {
    if (v.type == VAL_STR) return v.as.str ? v.as.str : "";
    if (v.type == VAL_NIL) return "nil";
    if (v.type == VAL_BOOL) return v.as.boolean ? "true" : "false";
    if (v.type == VAL_NUM) {
        static char bufs[4][64];
        static int next = 0;
        char* buf = bufs[next];
        next = (next + 1) & 3;
        snprintf(buf, 64, "%g", v.as.num);
        return buf;
    }
    return "<object>";
}

int jts_string_len(JtsVal s) {
    if (s.type == VAL_STR && s.as.str) return (int)strlen(s.as.str);
    return 0;
}

/* --- List operations --- */
JtsVal jts_list_new(void) {
    JtsVal v; v.type = VAL_LIST;
    v.as.list = (JtsList*)malloc(sizeof(JtsList));
    v.as.list->items = NULL;
    v.as.list->len = 0;
    v.as.list->cap = 0;
    return v;
}

JtsVal jts_new_list(void) { return jts_list_new(); }

/* Build a list literal. The element count is capped so a long literal cannot
   overflow the fixed argument buffer; extra elements are dropped. */
JtsVal jts_make_list(int n, ...) {
    JtsVal v = jts_list_new();
    if (n > 8) n = 8;
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        jts_list_push(v.as.list, va_arg(ap, JtsVal));
    }
    va_end(ap);
    return v;
}

static void ensure_cap(JtsList* l, int need) {
    if (l->cap < need) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = (JtsVal*)realloc(l->items, l->cap * sizeof(JtsVal));
    }
}

void jts_list_push(JtsList* l, JtsVal v) {
    ensure_cap(l, l->len + 1);
    l->items[l->len++] = v;
}

JtsVal jts_list_new2(JtsVal a, JtsVal b) {
    JtsVal v = jts_list_new();
    jts_list_push(v.as.list, a);
    jts_list_push(v.as.list, b);
    return v;
}

int jts_list_len(JtsVal v) {
    if (v.type == VAL_LIST && v.as.list) return v.as.list->len;
    if (v.type == VAL_STR && v.as.str) return (int)strlen(v.as.str);
    if (v.type == VAL_DICT && v.as.dict) return v.as.dict->len;
    return 0;
}

JtsVal jts_list_get(JtsVal v, int i) {
    if (v.type == VAL_LIST && v.as.list && i >= 0 && i < v.as.list->len)
        return v.as.list->items[i];
    if (v.type == VAL_STR && v.as.str) {
        int len = (int)strlen(v.as.str);
        if (i >= 0 && i < len) {
            char buf[2] = { v.as.str[i], '\0' };
            return jts_str_new(buf);
        }
    }
    return jts_nil();
}

JtsVal jts_get(JtsVal v, int i) { return jts_list_get(v, i); }

void jts_list_set(JtsVal v, int i, JtsVal val) {
    if (v.type == VAL_LIST && v.as.list) {
        ensure_cap(v.as.list, i + 1);
        if (i >= v.as.list->len) v.as.list->len = i + 1;
        v.as.list->items[i] = val;
    }
}

/* Generic indexing. Lists take an integer position, dicts take a key, and
   strings take a position. The transpiler emits one call shape for all of
   them, so a[i] and d["k"] do not have to be distinguished while parsing. */
JtsVal jts_index(JtsVal c, JtsVal key) {
    if (c.type == VAL_DICT) return jts_dict_get(c, key);
    if (key.type != VAL_NUM) return jts_nil();
    return jts_get(c, (int)key.as.num);
}

void jts_index_set(JtsVal c, JtsVal key, JtsVal val) {
    if (c.type == VAL_DICT) { jts_dict_set(c, key, val); return; }
    if (key.type != VAL_NUM) return;
    jts_list_set(c, (int)key.as.num, val);
}

JtsVal jts_index_del(JtsVal c, JtsVal key) {
    if (c.type == VAL_DICT) return jts_dict_del(c, key);
    if (key.type != VAL_NUM) return jts_nil();
    return jts_del(c, (int)key.as.num);
}

/* What a for-loop walks over. Iterating a dict yields its keys, which is what
   `for k of d` means; everything else iterates as itself. */
JtsVal jts_iterable(JtsVal v) {
    if (v.type == VAL_DICT) return jts_dict_keys(v);
    return v;
}

/* Remove element i, shifting the rest down. Returns the removed value. */
JtsVal jts_del(JtsVal v, int i) {
    if (v.type != VAL_LIST || !v.as.list) return jts_nil();
    JtsList* l = v.as.list;
    if (i < 0 || i >= l->len) return jts_nil();
    JtsVal removed = l->items[i];
    for (int k = i; k < l->len - 1; k++) l->items[k] = l->items[k + 1];
    l->len--;
    return removed;
}

/* Render a value into a caller-provided buffer. No shared/static storage, so
   several conversions can be live at once (jts_add needs two). */
static void jts_render(JtsVal v, char* buf, size_t cap) {
    switch (v.type) {
        case VAL_STR: {
            const char* s = v.as.str ? v.as.str : "";
            snprintf(buf, cap, "%s", s);
            break;
        }
        case VAL_NUM: snprintf(buf, cap, "%g", v.as.num); break;
        case VAL_BOOL: snprintf(buf, cap, "%s", v.as.boolean ? "true" : "false"); break;
        case VAL_NIL: snprintf(buf, cap, "nil"); break;
        default: snprintf(buf, cap, "<object>"); break;
    }
}

/* --- Arithmetic --- */
JtsVal jts_del(JtsVal v, int i);
JtsVal jts_add(JtsVal a, JtsVal b) {
    if (a.type == VAL_STR || b.type == VAL_STR) {
        /* Lengths are taken from the operands directly: generated source lines
           can be far longer than any fixed buffer, so nothing is truncated
           into a bounded temporary. */
        const char* pa = jts_cstr(a);
        const char* pb = jts_cstr(b);
        size_t la = (a.type == VAL_STR && a.as.str) ? strlen(a.as.str)
                  : (a.type == VAL_NUM ? (size_t)snprintf(NULL, 0, "%g", a.as.num) : strlen(pa));
        size_t lb = (b.type == VAL_STR && b.as.str) ? strlen(b.as.str)
                  : (b.type == VAL_NUM ? (size_t)snprintf(NULL, 0, "%g", b.as.num) : strlen(pb));
        char* buf = (char*)malloc(la + lb + 1);
        if (a.type == VAL_STR && a.as.str)      memcpy(buf, a.as.str, la);
        else                                     snprintf(buf, la + 1, "%g", a.as.num);
        if (b.type == VAL_STR && b.as.str)      memcpy(buf + la, b.as.str, lb);
        else                                     snprintf(buf + la, lb + 1, "%g", b.as.num);
        buf[la + lb] = '\0';
        JtsVal r = jts_str_new(buf);
        free(buf);
        return r;
    }
    return jts_num(a.as.num + b.as.num);
}

JtsVal jts_sub(JtsVal a, JtsVal b) {
    return jts_num(a.as.num - b.as.num);
}

JtsVal jts_mul(JtsVal a, JtsVal b) {
    return jts_num(a.as.num * b.as.num);
}

JtsVal jts_div(JtsVal a, JtsVal b) {
    if (b.as.num == 0) { fprintf(stderr, "Division by zero\n"); exit(1); }
    return jts_num(a.as.num / b.as.num);
}

JtsVal jts_mod(JtsVal a, JtsVal b) {
    return jts_num(fmod(a.as.num, b.as.num));
}

JtsVal jts_neg(JtsVal a) {
    return jts_num(-a.as.num);
}

/* --- Comparison --- */
JtsVal jts_eq(JtsVal a, JtsVal b) {
    if (a.type != b.type) return jts_bool(false);
    switch (a.type) {
        case VAL_NIL:   return jts_bool(true);
        case VAL_NUM:   return jts_bool(a.as.num == b.as.num);
        case VAL_BOOL:  return jts_bool(a.as.boolean == b.as.boolean);
        case VAL_STR:   return jts_bool(strcmp(a.as.str, b.as.str) == 0);
        case VAL_LIST: {
            if (jts_list_len(a) != jts_list_len(b)) return jts_bool(false);
            for (int i = 0; i < jts_list_len(a); i++) {
                if (!jts_eq(jts_list_get(a, i), jts_list_get(b, i)).as.boolean)
                    return jts_bool(false);
            }
            return jts_bool(true);
        }
        case VAL_DICT: {
            if (jts_dict_len(a) != jts_dict_len(b)) return jts_bool(false);
            for (int i = 0; i < jts_dict_len(a); i++) {
                JtsVal k = jts_str_new(a.as.dict->keys[i]);
                if (!jts_dict_has(b, k)) return jts_bool(false);
                if (!jts_eq(a.as.dict->vals[i], jts_dict_get(b, k)).as.boolean)
                    return jts_bool(false);
            }
            return jts_bool(true);
        }
        default:        return jts_bool(false);
    }
}

JtsVal jts_neq(JtsVal a, JtsVal b) { return jts_bool(!jts_eq(a, b).as.boolean); }

/* Ordering comparison. Strings compare lexicographically; everything else
   compares numerically. The transpiler relies on this to classify characters
   with tests like (c >= "a" and c <= "z"), so string ordering must work. */
static int jts_cmp(JtsVal a, JtsVal b) {
    if (a.type == VAL_STR || b.type == VAL_STR) {
        const char* sa = jts_cstr(a);
        const char* sb = jts_cstr(b);
        int r = strcmp(sa, sb);
        return r < 0 ? -1 : (r > 0 ? 1 : 0);
    }
    if (a.as.num < b.as.num) return -1;
    if (a.as.num > b.as.num) return 1;
    return 0;
}

JtsVal jts_lt(JtsVal a, JtsVal b)  { return jts_bool(jts_cmp(a, b) < 0); }
JtsVal jts_lte(JtsVal a, JtsVal b) { return jts_bool(jts_cmp(a, b) <= 0); }
JtsVal jts_gt(JtsVal a, JtsVal b)  { return jts_bool(jts_cmp(a, b) > 0); }
JtsVal jts_gte(JtsVal a, JtsVal b) { return jts_bool(jts_cmp(a, b) >= 0); }
JtsVal jts_not(JtsVal a) {
    if (a.type == VAL_BOOL) return jts_bool(!a.as.boolean);
    if (a.type == VAL_NIL) return jts_bool(true);
    if (a.type == VAL_NUM) return jts_bool(a.as.num == 0);
    return jts_bool(false);
}

/* --- I/O --- */
/* Print a value without a trailing newline, so containers can nest. */
void jts_show(JtsVal v) {
    switch (v.type) {
        case VAL_NIL:   printf("nil"); break;
        case VAL_NUM:   printf("%g", v.as.num); break;
        case VAL_BOOL:  printf("%s", v.as.boolean ? "true" : "false"); break;
        case VAL_STR:   printf("%s", v.as.str ? v.as.str : ""); break;
        case VAL_LIST:  {
            printf("[");
            for (int i = 0; i < jts_list_len(v); i++) {
                if (i) printf(", ");
                jts_show(jts_list_get(v, i));
            }
            printf("]");
            break;
        }
        case VAL_DICT: {
            printf("{");
            for (int i = 0; i < jts_dict_len(v); i++) {
                if (i) printf(", ");
                printf("%s: ", v.as.dict->keys[i]);
                jts_show(v.as.dict->vals[i]);
            }
            printf("}");
            break;
        }
        default:        printf("<object>"); break;
    }
}

void jts_say(JtsVal v) {
    jts_show(v);
    printf("\n");
}

JtsVal jts_ask(JtsVal prompt) {
    if (prompt.type == VAL_STR) printf("%s", prompt.as.str);
    char buf[1024];
    if (fgets(buf, sizeof(buf), stdin)) {
        int n = (int)strlen(buf);
        if (n > 0 && buf[n-1] == '\n') buf[n-1] = '\0';
        return jts_str_new(buf);
    }
    return jts_str_new("");
}

/* --- Builtins --- */
JtsVal jts_len(JtsVal v) {
    return jts_num((double)jts_list_len(v));
}

JtsVal jts_type(JtsVal v) {
    switch (v.type) {
        case VAL_NIL:   return jts_str_new("nil");
        case VAL_NUM:   return jts_str_new("number");
        case VAL_BOOL:  return jts_str_new("boolean");
        case VAL_STR:   return jts_str_new("string");
        case VAL_LIST:  return jts_str_new("list");
        case VAL_DICT:  return jts_str_new("dict");
        default:        return jts_str_new("unknown");
    }
}

JtsVal jts_to_str(JtsVal v) { return jts_str_new(jts_cstr(v)); }

JtsVal jts_to_int(JtsVal v) {
    double d = jts_to_num(v).as.num;
    return jts_num((double)(long long)d);
}

JtsVal jts_to_num(JtsVal v) {
    if (v.type == VAL_NUM) return v;
    if (v.type == VAL_STR) return jts_num(atof(v.as.str));
    return jts_num(0);
}

static int   jts_argc_saved = 0;
static char** jts_argv_saved = NULL;

void jts_set_args(int argc, char** argv) {
    jts_argc_saved = argc;
    jts_argv_saved = argv;
}

JtsVal jts_args(void) {
    JtsVal v = jts_list_new();
    for (int i = 0; i < jts_argc_saved; i++) {
        jts_list_push(v.as.list, jts_str_new(jts_argv_saved[i]));
    }
    return v;
}

/* --- String methods --- */
JtsVal jts_substring(JtsVal s, int start, int end) {
    if (s.type != VAL_STR || !s.as.str) return jts_str_new("");
    int len = (int)strlen(s.as.str);
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (start >= end) return jts_str_new("");
    char* buf = (char*)malloc(end - start + 1);
    memcpy(buf, s.as.str + start, end - start);
    buf[end - start] = '\0';
    JtsVal r = jts_str_new(buf);
    free(buf);
    return r;
}

JtsVal jts_find(JtsVal s, JtsVal needle) {
    if (s.type != VAL_STR || needle.type != VAL_STR) return jts_num(-1);
    char* pos = strstr(s.as.str, needle.as.str);
    if (pos == NULL) return jts_num(-1);
    return jts_num((double)(pos - s.as.str));
}

/* Build a string value from a raw buffer, copying it. */
static JtsVal jts_str_take(const char* p, size_t n) {
    char* buf = (char*)malloc(n + 1);
    memcpy(buf, p, n);
    buf[n] = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

static int jts_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

JtsVal jts_trim(JtsVal s) {
    if (s.type != VAL_STR || !s.as.str) return jts_str_new("");
    const char* p = s.as.str;
    size_t n = strlen(p);
    size_t a = 0;
    while (a < n && jts_is_space(p[a])) a++;
    while (n > a && jts_is_space(p[n - 1])) n--;
    return jts_str_take(p + a, n - a);
}

JtsVal jts_upper(JtsVal s) {
    if (s.type != VAL_STR || !s.as.str) return jts_str_new("");
    size_t n = strlen(s.as.str);
    char* buf = (char*)malloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        char c = s.as.str[i];
        buf[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    buf[n] = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

JtsVal jts_lower(JtsVal s) {
    if (s.type != VAL_STR || !s.as.str) return jts_str_new("");
    size_t n = strlen(s.as.str);
    char* buf = (char*)malloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        char c = s.as.str[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    buf[n] = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

JtsVal jts_contains(JtsVal s, JtsVal needle) {
    if (s.type != VAL_STR || needle.type != VAL_STR) return jts_bool(false);
    return jts_bool(strstr(s.as.str, needle.as.str) != NULL);
}

JtsVal jts_starts_with(JtsVal s, JtsVal prefix) {
    if (s.type != VAL_STR || prefix.type != VAL_STR) return jts_bool(false);
    size_t n = strlen(prefix.as.str);
    if (n > strlen(s.as.str)) return jts_bool(false);
    return jts_bool(strncmp(s.as.str, prefix.as.str, n) == 0);
}

JtsVal jts_ends_with(JtsVal s, JtsVal suffix) {
    if (s.type != VAL_STR || suffix.type != VAL_STR) return jts_bool(false);
    size_t ls = strlen(s.as.str), lx = strlen(suffix.as.str);
    if (lx > ls) return jts_bool(false);
    return jts_bool(strcmp(s.as.str + ls - lx, suffix.as.str) == 0);
}

JtsVal jts_replace(JtsVal s, JtsVal from, JtsVal to) {
    if (s.type != VAL_STR || from.type != VAL_STR || to.type != VAL_STR)
        return jts_str_new("");
    const char* src = s.as.str;
    const char* f   = from.as.str;
    const char* rep = to.as.str;
    size_t lf = strlen(f), lr = strlen(rep);
    if (lf == 0) return jts_str_take(src, strlen(src));
    /* Two passes: measure, then fill. */
    size_t count = 0;
    for (const char* p = src; (p = strstr(p, f)) != NULL; p += lf) count++;
    size_t total = strlen(src) + count * (lr > lf ? lr - lf : 0) - count * lf;
    char* buf = (char*)malloc(total + 1);
    char* w = buf;
    const char* p = src;
    while (1) {
        const char* hit = strstr(p, f);
        if (!hit) { size_t rest = strlen(p); memcpy(w, p, rest); w += rest; break; }
        size_t pre = (size_t)(hit - p);
        memcpy(w, p, pre); w += pre;
        memcpy(w, rep, lr); w += lr;
        p = hit + lf;
    }
    *w = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

JtsVal jts_split(JtsVal s, JtsVal sep) {
    JtsVal out = jts_list_new();
    if (s.type != VAL_STR || sep.type != VAL_STR || !sep.as.str[0]) {
        if (s.type == VAL_STR && s.as.str) jts_list_push(out.as.list, jts_str_new(s.as.str));
        return out;
    }
    const char* p = s.as.str;
    size_t ls = strlen(sep.as.str);
    while (1) {
        const char* hit = strstr(p, sep.as.str);
        if (!hit) { jts_list_push(out.as.list, jts_str_new(p)); break; }
        jts_list_push(out.as.list, jts_str_take(p, (size_t)(hit - p)));
        p = hit + ls;
    }
    return out;
}

/* Matches JTS GO's join(separator, list) argument order. */
JtsVal jts_join(JtsVal sep, JtsVal list) {
    if (list.type != VAL_LIST || !list.as.list) return jts_str_new("");
    const char* sp = (sep.type == VAL_STR && sep.as.str) ? sep.as.str : "";
    size_t ls = strlen(sp);
    size_t total = 0;
    for (int i = 0; i < list.as.list->len; i++) {
        total += strlen(jts_cstr(list.as.list->items[i]));
        if (i + 1 < list.as.list->len) total += ls;
    }
    char* buf = (char*)malloc(total + 1);
    char* w = buf;
    for (int i = 0; i < list.as.list->len; i++) {
        const char* piece = jts_cstr(list.as.list->items[i]);
        size_t lp = strlen(piece);
        memcpy(w, piece, lp); w += lp;
        if (i + 1 < list.as.list->len && ls) { memcpy(w, sp, ls); w += ls; }
    }
    *w = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

JtsVal jts_repeat(JtsVal s, int n) {
    if (s.type != VAL_STR || !s.as.str || n <= 0) return jts_str_new("");
    size_t l = strlen(s.as.str);
    char* buf = (char*)malloc(l * (size_t)n + 1);
    for (int k = 0; k < n; k++) memcpy(buf + (size_t)k * l, s.as.str, l);
    buf[l * (size_t)n] = '\0';
    JtsVal v = jts_str_new(buf);
    free(buf);
    return v;
}

JtsVal jts_read_file(JtsVal path) {
    if (path.type != VAL_STR) return jts_str_new("");
    FILE* f = fopen(path.as.str, "rb");
    if (!f) return jts_str_new("");
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char* buf = (char*)malloc(size + 1);
    size_t n = fread(buf, 1, size, f);
    buf[n] = '\0';
    fclose(f);
    JtsVal r = jts_str_new(buf);
    free(buf);
    return r;
}

JtsVal jts_write_file(JtsVal path, JtsVal content) {
    if (path.type != VAL_STR) return jts_bool(false);
    const char* c = jts_cstr(content);
    FILE* f = fopen(path.as.str, "wb");
    if (!f) return jts_bool(false);
    fputs(c, f);
    fclose(f);
    return jts_bool(true);
}
