#include "core/value.h"
#include "core/object.h"
#include "core/memory.h"
#include <string.h>

void init_value_array(ValueArray* array) {
    array->values = NULL;
    array->capacity = 0;
    array->count = 0;
}

void write_value_array(ValueArray* array, Value value) {
    if (array->capacity < array->count + 1) {
        int old_capacity = array->capacity;
        array->capacity = GROW_CAPACITY(old_capacity);
        array->values = GROW_ARRAY(Value, array->values,
                                   old_capacity, array->capacity);
    }
    array->values[array->count] = value;
    array->count++;
}

void free_value_array(ValueArray* array) {
    FREE_ARRAY(Value, array->values, array->capacity);
    init_value_array(array);
}

bool values_equal(Value a, Value b) {
    if (a.type != b.type) {
        if (IS_NUMERIC(a) && IS_NUMERIC(b)) {
            if (IS_INT(a) && IS_INT(b)) return AS_INT(a) == AS_INT(b);
            return (long double)AS_NUMERIC(a) == (long double)AS_NUMERIC(b);
        }
        return false;
    }
    switch (a.type) {
        case VAL_VOID:    return true;
        case VAL_BOOL:   return AS_BOOL(a) == AS_BOOL(b);
        case VAL_NUMBER: return AS_NUMBER(a) == AS_NUMBER(b);
        case VAL_INT:    return AS_INT(a) == AS_INT(b);
        case VAL_OBJ: {
            if (AS_OBJ(a)->type == OBJ_STRING && AS_OBJ(b)->type == OBJ_STRING) {
                ObjString* sa = AS_STRING(a);
                ObjString* sb = AS_STRING(b);
                return sa->length == sb->length &&
                       memcmp(sa->chars, sb->chars, sa->length) == 0;
            }
            return AS_OBJ(a) == AS_OBJ(b);
        }
        default:         return false;
    }
}

static void print_number(double number) {
    if (number == (long long)number) {
        printf("%lld", (long long)number);
    } else {
        printf("%g", number);
    }
}

void print_value(Value value) {
    switch (value.type) {
        case VAL_VOID:    printf("void"); break;
        case VAL_BOOL:    printf(AS_BOOL(value) ? "true" : "false"); break;
        case VAL_NUMBER:  print_number(AS_NUMBER(value)); break;
        case VAL_INT:     printf("%lld", (long long)AS_INT(value)); break;
        case VAL_OBJ:     print_obj(value); break;
    }
}

static int utf8_seq_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1; /* invalid byte: treat as one code point */
}

int jts_utf8_decode(const char* chars, int length, int offset, int* out_len) {
    if (offset < 0 || offset >= length) { if (out_len) *out_len = 0; return -1; }
    unsigned char c = (unsigned char)chars[offset];
    int n = utf8_seq_len(c);
    if (n > 1) {
        if (offset + n > length) n = length - offset;
        for (int i = 1; i < n; i++) {
            if (((unsigned char)chars[offset + i] & 0xC0) != 0x80) { if (out_len) *out_len = 1; return c; }
        }
    }
    if (out_len) *out_len = n;
    switch (n) {
        case 1: return c;
        case 2: return ((c & 0x1F) << 6) | ((unsigned char)chars[offset + 1] & 0x3F);
        case 3: return ((c & 0x0F) << 12) | (((unsigned char)chars[offset + 1] & 0x3F) << 6) | ((unsigned char)chars[offset + 2] & 0x3F);
        default: return ((c & 0x07) << 18) | (((unsigned char)chars[offset + 1] & 0x3F) << 12) | (((unsigned char)chars[offset + 2] & 0x3F) << 6) | ((unsigned char)chars[offset + 3] & 0x3F);
    }
}

int jts_utf8_encode(char* out, int cp) {
    unsigned char* o = (unsigned char*)out;
    if (cp < 0x80) { o[0] = (unsigned char)cp; return 1; }
    if (cp < 0x800) { o[0] = 0xC0 | (cp >> 6); o[1] = 0x80 | (cp & 0x3F); return 2; }
    if (cp < 0x10000) { o[0] = 0xE0 | (cp >> 12); o[1] = 0x80 | ((cp >> 6) & 0x3F); o[2] = 0x80 | (cp & 0x3F); return 3; }
    o[0] = 0xF0 | (cp >> 18); o[1] = 0x80 | ((cp >> 12) & 0x3F); o[2] = 0x80 | ((cp >> 6) & 0x3F); o[3] = 0x80 | (cp & 0x3F); return 4;
}

int jts_utf8_count(const char* chars, int length) {
    int count = 0;
    for (int i = 0; i < length; ) {
        int n = utf8_seq_len((unsigned char)chars[i]);
        if (i + n > length) n = length - i;
        i += n;
        count++;
    }
    return count;
}

int jts_utf8_offset(const char* chars, int length, int index) {
    int count = jts_utf8_count(chars, length);
    if (index < 0) index += count;
    if (index < 0 || index > count) return -1;
    if (index == count) return length;
    int seen = 0;
    for (int i = 0; i < length; ) {
        if (seen == index) return i;
        int n = utf8_seq_len((unsigned char)chars[i]);
        if (i + n > length) n = length - i;
        i += n;
        seen++;
    }
    return length;
}

Value number_to_string(double num) {
    char buffer[64];
    if (num == (long long)num) {
        snprintf(buffer, sizeof(buffer), "%lld", (long long)num);
    } else {
        snprintf(buffer, sizeof(buffer), "%g", num);
    }
    ObjString* result = copy_string(buffer, (int)strlen(buffer));
    return OBJ_VAL(result);
}
