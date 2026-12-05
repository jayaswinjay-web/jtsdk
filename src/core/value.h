#ifndef jts_value_h
#define jts_value_h

#include "common.h"

typedef struct Obj Obj;
typedef struct ObjString ObjString;

typedef enum {
    VAL_VOID,
    VAL_BOOL,
    VAL_NUMBER,
    VAL_OBJ,
    VAL_INT
} ValueType;

typedef struct {
    ValueType type;
    union {
        bool boolean;
        double number;
        Obj* obj;
        int64_t integer;
    } as;
} Value;

#define IS_VOID(value)    ((value).type == VAL_VOID)
#define IS_BOOL(value)    ((value).type == VAL_BOOL)
#define IS_NUMBER(value)  ((value).type == VAL_NUMBER)
#define IS_OBJ(value)     ((value).type == VAL_OBJ)
#define IS_INT(value)     ((value).type == VAL_INT)
#define IS_NUMERIC(value) (IS_NUMBER(value) || IS_INT(value))

#define AS_BOOL(value)    ((value).as.boolean)
#define AS_NUMBER(value)  ((value).as.number)
#define AS_OBJ(value)     ((value).as.obj)
#define AS_INT(value)     ((value).as.integer)

static inline double AS_NUMERIC(Value value) {
    return value.type == VAL_INT ? (double)value.as.integer : value.as.number;
}

static inline Value BOOL_VAL(bool b)    { Value v; v.type = VAL_BOOL; v.as.boolean = b; return v; }
static inline Value NUMBER_VAL(double n){ Value v; v.type = VAL_NUMBER; v.as.number = n; return v; }
static inline Value OBJ_VAL(void* o)   { Value v; v.type = VAL_OBJ; v.as.obj = (Obj*)o; return v; }
static inline Value INT_VAL(int64_t n) { Value v; v.type = VAL_INT; v.as.integer = n; return v; }
static inline Value VOID_VALUE(void)     { Value v; v.type = VAL_VOID; v.as.number = 0; return v; }
#define VOID_VAL VOID_VALUE()

bool values_equal(Value a, Value b);
void print_value(Value value);
Value number_to_string(double num);

/* UTF-8 helpers: strings are stored as UTF-8 bytes, but len/indexing
   semantics are by code point (so len("한글") == 2, len("தமிழ்") == 5). */
int jts_utf8_count(const char* chars, int length);
int jts_utf8_offset(const char* chars, int length, int index); /* byte offset of code point index; index may be negative (from end); -1 if out of range; index == count gives length */
int jts_utf8_decode(const char* chars, int length, int offset, int* out_len); /* returns code point, or -1 on invalid */
int jts_utf8_encode(char* out, int cp); /* writes encoding, returns byte count */

typedef struct {
    int capacity;
    int count;
    Value* values;
} ValueArray;

void init_value_array(ValueArray* array);
void write_value_array(ValueArray* array, Value value);
void free_value_array(ValueArray* array);

#endif
