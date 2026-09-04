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

const char* jts_cstr(JtsVal v) {
    switch (v.type) {
        case VAL_STR: return v.as.str ? v.as.str : "";
        case VAL_NUM: {
            static char buf[64];
            snprintf(buf, sizeof(buf), "%g", v.as.num);
            return buf;
        }
        case VAL_BOOL: return v.as.boolean ? "true" : "false";
        case VAL_NIL: return "nil";
        default: return "<object>";
    }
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

/* --- Arithmetic --- */
JtsVal jts_add(JtsVal a, JtsVal b) {
    if (a.type == VAL_STR || b.type == VAL_STR) {
        const char* sa = jts_cstr(a);
        const char* sb = jts_cstr(b);
        int la = (int)strlen(sa), lb = (int)strlen(sb);
        char* buf = (char*)malloc(la + lb + 1);
        memcpy(buf, sa, la);
        memcpy(buf + la, sb, lb + 1);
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
        default:        return jts_bool(false);
    }
}

JtsVal jts_neq(JtsVal a, JtsVal b) { return jts_bool(!jts_eq(a, b).as.boolean); }
JtsVal jts_lt(JtsVal a, JtsVal b)  { return jts_bool(a.as.num < b.as.num); }
JtsVal jts_lte(JtsVal a, JtsVal b) { return jts_bool(a.as.num <= b.as.num); }
JtsVal jts_gt(JtsVal a, JtsVal b)  { return jts_bool(a.as.num > b.as.num); }
JtsVal jts_gte(JtsVal a, JtsVal b) { return jts_bool(a.as.num >= b.as.num); }
JtsVal jts_not(JtsVal a) {
    if (a.type == VAL_BOOL) return jts_bool(!a.as.boolean);
    if (a.type == VAL_NIL) return jts_bool(true);
    if (a.type == VAL_NUM) return jts_bool(a.as.num == 0);
    return jts_bool(false);
}

/* --- I/O --- */
void jts_say(JtsVal v) {
    switch (v.type) {
        case VAL_NIL:   printf("nil\n"); break;
        case VAL_NUM:   printf("%g\n", v.as.num); break;
        case VAL_BOOL:  printf("%s\n", v.as.boolean ? "true" : "false"); break;
        case VAL_STR:   printf("%s\n", v.as.str ? v.as.str : ""); break;
        case VAL_LIST:  printf("<list len=%d>\n", jts_list_len(v)); break;
        default:        printf("<object>\n"); break;
    }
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
        default:        return jts_str_new("unknown");
    }
}

JtsVal jts_to_str(JtsVal v) { return jts_str_new(jts_cstr(v)); }

JtsVal jts_to_num(JtsVal v) {
    if (v.type == VAL_NUM) return v;
    if (v.type == VAL_STR) return jts_num(atof(v.as.str));
    return jts_num(0);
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
