#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <float.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#pragma comment(lib, "ws2_32.lib")
typedef int socklen_t;
#define GET_CWD _getcwd
#define STRCASECMP _stricmp
#elif !defined(__EMSCRIPTEN__)
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <strings.h>
#include <netdb.h>
#include <errno.h>
typedef int SOCKET;
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#define closesocket close
#define GET_CWD getcwd
#define STRCASECMP strcasecmp
#else
/* Emscripten/WASM: no native sockets, limited POSIX. */
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>
#include <errno.h>
typedef int SOCKET;
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#define closesocket close
#define GET_CWD getcwd
#define STRCASECMP strcasecmp
#endif

/* Returns 1 if something is already listening on 127.0.0.1:port. */
static int port_in_use(int port) {
    if (port <= 0 || port > 65535) return 0;
#ifdef __EMSCRIPTEN__
    (void)port;
    return 0;
#elif defined(_WIN32)
    SOCKET probe = socket(AF_INET, SOCK_STREAM, 0);
    if (probe == INVALID_SOCKET) return 0;
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons((unsigned short)port);
    int connected = connect(probe, (struct sockaddr*)&addr, sizeof(addr));
    closesocket(probe);
    return connected == 0;
#else
    int probe = socket(AF_INET, SOCK_STREAM, 0);
    if (probe < 0) return 0;
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons((unsigned short)port);
    int connected = connect(probe, (struct sockaddr*)&addr, sizeof(addr));
    close(probe);
    return connected == 0;
#endif
}

static int jts_argc = 0;
static const char** jts_argv = NULL;

static char native_error_buf[512] = "";

const char* native_last_error(void) { return native_error_buf; }
void native_clear_last_error(void) { native_error_buf[0] = '\0'; }
void native_set_last_error(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(native_error_buf, sizeof(native_error_buf), format, args);
    va_end(args);
}

void set_program_args(int argc, const char** argv) {
    jts_argc = argc;
    jts_argv = argv;
}

#include "vm/native.h"
#include "vm/vm.h"
#include "core/object.h"
#include "core/memory.h"
#include "gui/gui.h"

static bool native_dict_pop(int arg_count, Value* args, Value* result);

static ObjString* value_to_display_string(Value value) {
    if (IS_STRING(value)) return AS_STRING(value);
    if (IS_INT(value)) { char nb[32]; snprintf(nb, sizeof(nb), "%lld", (long long)AS_INT(value)); return copy_string(nb, (int)strlen(nb)); }
    if (IS_NUMERIC(value)) return AS_STRING(number_to_string(AS_NUMERIC(value)));
    if (IS_BOOL(value)) {
        return copy_string(AS_BOOL(value) ? "true" : "false",
                           AS_BOOL(value) ? 4 : 5);
    }
    if (IS_VOID(value)) return copy_string("void", 4);
    return copy_string("<?>", 4);
}

/* Growable buffer + recursive formatter used by str() for containers. */
typedef struct {
    char* data;
    int len;
    int cap;
} JtsStrBuilder;

static void jts_sb_init(JtsStrBuilder* sb) {
    sb->cap = 64;
    sb->len = 0;
    sb->data = ALLOCATE(char, sb->cap);
}

static void jts_sb_free(JtsStrBuilder* sb) {
    FREE_ARRAY(char, sb->data, sb->cap);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void jts_sb_reserve(JtsStrBuilder* sb, int extra) {
    if (sb->len + extra <= sb->cap) return;
    int old_cap = sb->cap;
    while (sb->len + extra > sb->cap) sb->cap *= 2;
    sb->data = GROW_ARRAY(char, sb->data, old_cap, sb->cap);
}

static void jts_sb_putn(JtsStrBuilder* sb, const char* s, int n) {
    jts_sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, (size_t)n);
    sb->len += n;
}

static void jts_sb_puts(JtsStrBuilder* sb, const char* s) {
    jts_sb_putn(sb, s, (int)strlen(s));
}

static void jts_sb_putc(JtsStrBuilder* sb, char c) {
    jts_sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
}

static void jts_str_value_into(JtsStrBuilder* sb, Value value, int depth) {
    if (depth > 32) { jts_sb_puts(sb, "..."); return; }
    if (IS_STRING(value)) {
        jts_sb_putc(sb, '"');
        jts_sb_putn(sb, AS_STRING(value)->chars, AS_STRING(value)->length);
        jts_sb_putc(sb, '"');
    } else if (IS_INT(value)) {
        char num[32];
        int n = snprintf(num, sizeof(num), "%lld", (long long)AS_INT(value));
        jts_sb_putn(sb, num, n);
    } else if (IS_NUMBER(value)) {
        Value str = number_to_string(AS_NUMBER(value));
        jts_sb_putn(sb, AS_STRING(str)->chars, AS_STRING(str)->length);
    } else if (IS_BOOL(value)) {
        jts_sb_puts(sb, AS_BOOL(value) ? "true" : "false");
    } else if (IS_VOID(value)) {
        jts_sb_puts(sb, "void");
    } else if (IS_LIST(value)) {
        ObjList* list = AS_LIST(value);
        jts_sb_putc(sb, '[');
        for (int i = 0; i < list->count; i++) {
            if (i > 0) jts_sb_puts(sb, ", ");
            jts_str_value_into(sb, list->values[i], depth + 1);
        }
        jts_sb_putc(sb, ']');
    } else if (IS_DICT(value)) {
        ObjDict* dict = AS_DICT(value);
        jts_sb_putc(sb, '{');
        bool first = true;
        for (int i = 0; i < dict->entries.capacity; i++) {
            ObjString* key = dict->entries.entries[i].key;
            if (key == NULL) continue;
            if (key->length == 3 && memcmp(key->chars, "\x1fns", 3) == 0) continue;
            if (!first) jts_sb_puts(sb, ", ");
            first = false;
            jts_str_value_into(sb, OBJ_VAL(key), depth + 1);
            jts_sb_puts(sb, ": ");
            jts_str_value_into(sb, dict->entries.entries[i].value, depth + 1);
        }
        jts_sb_putc(sb, '}');
    } else if (IS_SET(value)) {
        ObjSet* set = AS_SET(value);
        jts_sb_putc(sb, '{');
        for (int i = 0; i < set->count; i++) {
            if (i > 0) jts_sb_puts(sb, ", ");
            jts_str_value_into(sb, set->values[i], depth + 1);
        }
        jts_sb_putc(sb, '}');
    } else if (IS_INSTANCE(value)) {
        Value svalue;
        if (jts_instance_string_value(value, &svalue) && IS_STRING(svalue)) {
            jts_sb_putn(sb, AS_STRING(svalue)->chars, AS_STRING(svalue)->length);
        } else {
            jts_sb_puts(sb, "<instance>");
        }
    } else {
        jts_sb_putc(sb, '?');
    }
}

static bool native_print(int arg_count, Value* args, Value* result) {
    for (int i = 0; i < arg_count; i++) {
        if (i > 0) printf(" ");
        Value svalue;
        if (jts_instance_string_value(args[i], &svalue) && IS_STRING(svalue)) {
            printf("%s", AS_CSTRING(svalue));
        } else {
            print_value(args[i]);
        }
    }
    printf("\n");
    fflush(stdout);
    *result = VOID_VAL;
    return true;
}

#ifdef __EMSCRIPTEN__
/* Uses Asyncify: suspends WASM until JS provides input. */
EM_JS(char*, jts_read_stdin_js, (), {
  return Asyncify.handleSleep(function(wakeUp) {
    globalThis.__jtsWakeInput = function(s) {
      try {
        if (s === null || s === undefined) { wakeUp(0); return; }
        s = String(s);
        var mallocFn = (typeof _malloc === 'function') ? _malloc : Module._malloc;
        var lenFn = (typeof lengthBytesUTF8 === 'function') ? lengthBytesUTF8 : Module.lengthBytesUTF8;
        var strFn = (typeof stringToUTF8 === 'function') ? stringToUTF8 : Module.stringToUTF8;
        var n = lenFn(s) + 1;
        var buf = mallocFn(n);
        strFn(s, buf, n);
        wakeUp(buf);
      } catch (e) {
        console.error('JTS stdin wake error', e);
        wakeUp(0);
      }
    };
    try {
      if (typeof globalThis.JTS_stdin_request === 'function') {
        globalThis.JTS_stdin_request();
      } else {
        globalThis.__jtsWakeInput(null);
      }
    } catch (e) {
      console.error('JTS stdin request error', e);
      globalThis.__jtsWakeInput(null);
    }
  });
});
#endif

static bool native_input(int arg_count, Value* args, Value* result) {
    if (arg_count > 0 && IS_STRING(args[0])) {
        printf("%s", AS_CSTRING(args[0]));
        fflush(stdout);
    }

    char buffer[1024];
    buffer[0] = '\0';
    bool got = false;

#ifdef __EMSCRIPTEN__
    {
        char* js = jts_read_stdin_js();
        if (js != NULL) {
            strncpy(buffer, js, sizeof(buffer) - 1);
            buffer[sizeof(buffer) - 1] = '\0';
            free(js);
            got = true;
        }
    }
#else
    if (fgets(buffer, sizeof(buffer), stdin) != NULL) {
        got = true;
    }
#endif

    if (got) {
        size_t len = strlen(buffer);
        if (len > 0 && buffer[len - 1] == '\n') {
            buffer[--len] = '\0';
        }
        if (len > 0 && buffer[len - 1] == '\r') {
            buffer[--len] = '\0';
        }

        if (len == 4 && memcmp(buffer, "true", 4) == 0) {
            *result = BOOL_VAL(true);
        } else if (len == 5 && memcmp(buffer, "false", 5) == 0) {
            *result = BOOL_VAL(false);
        } else if (len == 4 && memcmp(buffer, "void", 4) == 0) {
            *result = VOID_VAL;
        } else {
            char* end;
            double num = strtod(buffer, &end);
            if (*end == '\0' && end != buffer) {
                *result = NUMBER_VAL(num);
            } else {
                *result = OBJ_VAL(copy_string(buffer, (int)len));
            }
        }
    } else {
        fprintf(stderr, "JTS GO: ask() expected input but no input was provided\n");
        return false;
    }
    return true;
}

static bool native_len(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: len() expects 1 argument\n");
        return false;
    }
    if (IS_STRING(args[0])) {
        ObjString* s = AS_STRING(args[0]);
        *result = NUMBER_VAL((double)jts_utf8_count(s->chars, s->length));
        return true;
    }
    if (IS_LIST(args[0])) {
        *result = NUMBER_VAL((double)AS_LIST(args[0])->count);
        return true;
    }
    if (IS_DICT(args[0])) {
        *result = NUMBER_VAL((double)AS_DICT(args[0])->entries.live);
        return true;
    }
    if (IS_SET(args[0])) {
        *result = NUMBER_VAL((double)AS_SET(args[0])->count);
        return true;
    }
    if (IS_TENSOR(args[0])) {
        *result = NUMBER_VAL((double)AS_TENSOR(args[0])->size);
        return true;
    }
    if (IS_MATRIX(args[0])) {
        *result = NUMBER_VAL((double)(AS_MATRIX(args[0])->rows * AS_MATRIX(args[0])->cols));
        return true;
    }
    fprintf(stderr, "JTS GO: len() argument must be a string, list, dict, set, tensor, or matrix\n");
    return false;
}

static bool native_type(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: type() expects 1 argument\n");
        return false;
    }
    const char* type_name = "unknown";
    switch (args[0].type) {
        case VAL_VOID:     type_name = "void"; break;
        case VAL_BOOL:    type_name = "boolean"; break;
        case VAL_NUMBER:  type_name = "number"; break;
        case VAL_INT:     type_name = "integer"; break;
        case VAL_OBJ:
            if (IS_STRING(args[0])) {
                type_name = "string";
            } else if (IS_FUNCTION(args[0]) || IS_CLOSURE(args[0])) {
                type_name = "function";
            } else if (IS_LIST(args[0])) {
                type_name = "list";
            } else if (IS_DICT(args[0])) {
                type_name = "dict";
            } else if (IS_SET(args[0])) {
                type_name = "set";
            } else if (IS_CLASS(args[0])) {
                type_name = "class";
            } else if (IS_INSTANCE(args[0])) {
                type_name = "instance";
            } else if (IS_TENSOR(args[0])) {
                type_name = "tensor";
            } else if (IS_MATRIX(args[0])) {
                type_name = "matrix";
            } else if (IS_HTTP_SERVER(args[0])) {
                type_name = "http_server";
            } else {
                type_name = "object";
            }
            break;
    }
    *result = OBJ_VAL(copy_string(type_name, (int)strlen(type_name)));
    return true;
}

static bool native_append(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) {
        fprintf(stderr, "JTS GO: append() expects 2 arguments (list, value)\n");
        return false;
    }
    if (!IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: append() first argument must be a list\n");
        return false;
    }
    list_append(AS_LIST(args[0]), args[1]);
    *result = args[0];
    return true;
}

static bool native_number(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: number() expects 1 argument\n");
        return false;
    }
    if (IS_NUMERIC(args[0])) {
        *result = args[0];
        return true;
    }
    if (IS_STRING(args[0])) {
        char* end;
        double value = strtod(AS_CSTRING(args[0]), &end);
        if (*end != '\0') {
            fprintf(stderr, "JTS GO: number() invalid conversion from '%s'\n", AS_CSTRING(args[0]));
            return false;
        }
        *result = NUMBER_VAL(value);
        return true;
    }
    fprintf(stderr, "JTS GO: number() argument must be a string or number\n");
    return false;
}

static bool native_string(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: str() expects 1 argument\n");
        return false;
    }
    if (IS_STRING(args[0])) {
        *result = args[0];
        return true;
    }
    {
        Value svalue;
        if (jts_instance_string_value(args[0], &svalue)) {
            *result = IS_STRING(svalue) ? svalue : OBJ_VAL(value_to_display_string(svalue));
            return true;
        }
    }
    if (IS_NUMERIC(args[0])) {
        Value str = number_to_string(AS_NUMERIC(args[0]));
        *result = str;
        return true;
    }
    if (IS_BOOL(args[0])) {
        if (AS_BOOL(args[0])) {
            *result = OBJ_VAL(copy_string("true", 4));
        } else {
            *result = OBJ_VAL(copy_string("false", 5));
        }
        return true;
    }
    if (IS_VOID(args[0])) {
        *result = OBJ_VAL(copy_string("void", 4));
        return true;
    }
    if (IS_TENSOR(args[0])) {
        ObjTensor* t = AS_TENSOR(args[0]);
        char buf[256];
        int pos = 0;
        buf[pos++] = '[';
        for (int i = 0; i < t->size && pos < 250; i++) {
            if (i > 0) { buf[pos++] = ','; buf[pos++] = ' '; }
            Value v = NUMBER_VAL(t->data[i]);
            ObjString* s = AS_STRING(number_to_string(AS_NUMERIC(v)));
            int copy_len = s->length;
            if (pos + copy_len > 250) copy_len = 250 - pos;
            memcpy(buf + pos, s->chars, copy_len);
            pos += copy_len;
        }
        buf[pos++] = ']';
        buf[pos] = '\0';
        *result = OBJ_VAL(copy_string(buf, pos));
        return true;
    }
    if (IS_MATRIX(args[0])) {
        ObjMatrix* m = AS_MATRIX(args[0]);
        char buf[512];
        int pos = 0;
        buf[pos++] = '[';
        for (int i = 0; i < m->rows && pos < 500; i++) {
            if (i > 0) { buf[pos++] = '\n'; }
            buf[pos++] = '[';
            for (int j = 0; j < m->cols && pos < 500; j++) {
                if (j > 0) { buf[pos++] = ','; buf[pos++] = ' '; }
                Value v = NUMBER_VAL(m->data[i][j]);
                ObjString* s = AS_STRING(number_to_string(AS_NUMERIC(v)));
                int copy_len = s->length;
                if (pos + copy_len > 500) copy_len = 500 - pos;
                memcpy(buf + pos, s->chars, copy_len);
                pos += copy_len;
            }
            buf[pos++] = ']';
        }
        buf[pos++] = ']';
        buf[pos] = '\0';
        *result = OBJ_VAL(copy_string(buf, pos));
        return true;
    }
    if (IS_LIST(args[0]) || IS_DICT(args[0]) || IS_SET(args[0])) {
        JtsStrBuilder sb;
        jts_sb_init(&sb);
        jts_str_value_into(&sb, args[0], 0);
        *result = OBJ_VAL(copy_string(sb.data, sb.len));
        jts_sb_free(&sb);
        return true;
    }
    fprintf(stderr, "JTS GO: str() unsupported type\n");
    return false;
}

static bool native_math(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) {
        fprintf(stderr, "JTS GO: math() expects 2 arguments (function, value)\n");
        return false;
    }
    if (!IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: math() first argument must be a string\n");
        return false;
    }
    if (!IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: math() second argument must be a number\n");
        return false;
    }
    const char* func = AS_CSTRING(args[0]);
    double x = AS_NUMERIC(args[1]);
    if (strcmp(func, "sin") == 0) *result = NUMBER_VAL(sin(x));
    else if (strcmp(func, "cos") == 0) *result = NUMBER_VAL(cos(x));
    else if (strcmp(func, "tan") == 0) *result = NUMBER_VAL(tan(x));
    else if (strcmp(func, "sqrt") == 0) *result = NUMBER_VAL(sqrt(x));
    else if (strcmp(func, "abs") == 0) *result = NUMBER_VAL(fabs(x));
    else if (strcmp(func, "log") == 0) *result = NUMBER_VAL(log(x));
    else if (strcmp(func, "exp") == 0) *result = NUMBER_VAL(exp(x));
    else if (strcmp(func, "pow") == 0) *result = NUMBER_VAL(pow(x, AS_NUMERIC(args[1])));
    else if (strcmp(func, "floor") == 0) *result = NUMBER_VAL(floor(x));
    else if (strcmp(func, "ceil") == 0) *result = NUMBER_VAL(ceil(x));
    else if (strcmp(func, "round") == 0) *result = NUMBER_VAL(round(x));
    else { fprintf(stderr, "JTS GO: unknown math function '%s'\n", func); return false; }
    return true;
}

static bool native_tensor(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: tensor() expects 1 argument (nested list)\n");
        return false;
    }
    if (!IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: tensor() argument must be a list\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    int ndim = 1;
    int* shape = (int*)reallocate(NULL, 0, sizeof(int) * 4);
    shape[0] = list->count;
    shape[1] = shape[2] = shape[3] = 0;
    int total = list->count;
    double* data = (double*)reallocate(NULL, 0, sizeof(double) * total);
    for (int i = 0; i < list->count; i++) {
        if (IS_NUMERIC(list->values[i])) {
            data[i] = AS_NUMERIC(list->values[i]);
        } else if (IS_LIST(list->values[i])) {
            ObjList* inner = AS_LIST(list->values[i]);
            shape[1] = inner->count;
            total = shape[0] * shape[1];
            data = (double*)reallocate(data, sizeof(double) * (i), sizeof(double) * total);
            for (int j = 0; j < inner->count; j++) {
                if (IS_NUMERIC(inner->values[j])) {
                    data[i * shape[1] + j] = AS_NUMERIC(inner->values[j]);
                } else {
                    data[i * shape[1] + j] = 0.0;
                }
            }
            ndim = 2;
        } else {
            data[i] = 0.0;
        }
    }
    *result = OBJ_VAL(new_tensor(ndim, shape, data));
    return true;
}

static bool native_matrix(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: matrix() expects at least 1 argument\n");
        return false;
    }
    if (!IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: matrix() argument must be a nested list\n");
        return false;
    }
    ObjList* rows_list = AS_LIST(args[0]);
    int rows = rows_list->count;
    int cols = 0;
    if (rows > 0 && IS_LIST(rows_list->values[0])) {
        cols = AS_LIST(rows_list->values[0])->count;
    }
    double** data = (double**)reallocate(NULL, 0, sizeof(double*) * rows);
    for (int i = 0; i < rows; i++) {
        data[i] = (double*)reallocate(NULL, 0, sizeof(double) * cols);
        if (IS_LIST(rows_list->values[i])) {
            ObjList* row = AS_LIST(rows_list->values[i]);
            for (int j = 0; j < cols; j++) {
                if (j < row->count && IS_NUMERIC(row->values[j])) {
                    data[i][j] = AS_NUMERIC(row->values[j]);
                } else {
                    data[i][j] = 0.0;
                }
            }
        }
    }
    *result = OBJ_VAL(new_matrix(rows, cols, data));
    return true;
}

static bool native_matmul(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) {
        fprintf(stderr, "JTS GO: matmul() expects 2 arguments\n");
        return false;
    }
    if (!IS_MATRIX(args[0]) || !IS_MATRIX(args[1])) {
        fprintf(stderr, "JTS GO: matmul() arguments must be matrices\n");
        return false;
    }
    ObjMatrix* a = AS_MATRIX(args[0]);
    ObjMatrix* b = AS_MATRIX(args[1]);
    if (a->cols != b->rows) {
        fprintf(stderr, "JTS GO: matmul() incompatible dimensions (%dx%d) * (%dx%d)\n",
                a->rows, a->cols, b->rows, b->cols);
        return false;
    }
    double** data = (double**)reallocate(NULL, 0, sizeof(double*) * a->rows);
    for (int i = 0; i < a->rows; i++) {
        data[i] = (double*)reallocate(NULL, 0, sizeof(double) * b->cols);
        for (int j = 0; j < b->cols; j++) {
            double sum = 0.0;
            for (int k = 0; k < a->cols; k++) {
                sum += a->data[i][k] * b->data[k][j];
            }
            data[i][j] = sum;
        }
    }
    *result = OBJ_VAL(new_matrix(a->rows, b->cols, data));
    return true;
}

static bool native_sigmoid(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: sigmoid() expects 1 argument\n");
        return false;
    }
    if (!IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: sigmoid() argument must be a number\n");
        return false;
    }
    double x = AS_NUMERIC(args[0]);
    *result = NUMBER_VAL(1.0 / (1.0 + exp(-x)));
    return true;
}

static bool native_relu(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: relu() expects 1 argument\n");
        return false;
    }
    if (!IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: relu() argument must be a number\n");
        return false;
    }
    double x = AS_NUMERIC(args[0]);
    *result = NUMBER_VAL(x > 0 ? x : 0);
    return true;
}

static bool native_mse(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) {
        fprintf(stderr, "JTS GO: mse() expects 2 arguments\n");
        return false;
    }
    if (!IS_LIST(args[0]) || !IS_LIST(args[1])) {
        fprintf(stderr, "JTS GO: mse() arguments must be lists\n");
        return false;
    }
    ObjList* predicted = AS_LIST(args[0]);
    ObjList* actual = AS_LIST(args[1]);
    if (predicted->count != actual->count) {
        fprintf(stderr, "JTS GO: mse() lists must have same length\n");
        return false;
    }
    double sum = 0.0;
    for (int i = 0; i < predicted->count; i++) {
        if (IS_NUMERIC(predicted->values[i]) && IS_NUMERIC(actual->values[i])) {
            double diff = AS_NUMERIC(predicted->values[i]) - AS_NUMERIC(actual->values[i]);
            sum += diff * diff;
        }
    }
    *result = NUMBER_VAL(sum / predicted->count);
    return true;
}

static bool native_http_server(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: http_server() expects at least 1 argument (port)\n");
        return false;
    }
    if (!IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: http_server() first argument must be a port number\n");
        return false;
    }
    int port = (int)AS_NUMERIC(args[0]);
    ObjHttpServer* server = new_http_server(port);
    if (arg_count > 1) {
        server->handler = args[1];
    } else {
        server->handler = OBJ_VAL(copy_string("<html><body><h1>JTS GO Server</h1></body></html>", 46));
    }
    *result = OBJ_VAL(server);
    return true;
}

static bool native_http_route(int arg_count, Value* args, Value* result) {
    if (arg_count != 4) {
        fprintf(stderr, "JTS GO: http_route() expects 4 arguments (server, method, path, body)\n");
        return false;
    }
    if (!IS_HTTP_SERVER(args[0])) {
        fprintf(stderr, "JTS GO: http_route() first argument must be an http_server\n");
        return false;
    }
    if (!IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: http_route() method must be a string (GET, POST, etc.)\n");
        return false;
    }
    if (!IS_STRING(args[2])) {
        fprintf(stderr, "JTS GO: http_route() path must be a string (e.g. \"/\")\n");
        return false;
    }

    ObjHttpServer* server = AS_HTTP_SERVER(args[0]);
    if (server->route_count >= MAX_ROUTES) {
        fprintf(stderr, "JTS GO: http_route() too many routes (max %d)\n", MAX_ROUTES);
        return false;
    }

    HttpRoute* route = &server->routes[server->route_count];
    const char* method = AS_CSTRING(args[1]);
    const char* path = AS_CSTRING(args[2]);
    strncpy(route->method, method, MAX_METHOD_LEN - 1);
    route->method[MAX_METHOD_LEN - 1] = '\0';
    strncpy(route->path, path, MAX_PATH_LEN - 1);
    route->path[MAX_PATH_LEN - 1] = '\0';
    route->body = args[3];
    server->route_count++;

    *result = VOID_VAL;
    return true;
}

/* Global state for the currently-handled HTTP request (set per-request) */
static char g_http_method[16] = {0};
static char g_http_path[256] = {0};
static char g_http_body[8192] = {0};

static bool native_http_start(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: http_start() expects 1 argument\n");
        return false;
    }
    if (!IS_HTTP_SERVER(args[0])) {
        fprintf(stderr, "JTS GO: http_start() argument must be an http_server\n");
        return false;
    }

#ifdef __EMSCRIPTEN__
    fprintf(stderr, "JTS GO: http_start() is not supported in the browser playground runtime\n");
    *result = VOID_VAL;
    return false;
#else
    ObjHttpServer* server = AS_HTTP_SERVER(args[0]);
    int port = server->port;

    const char* body = "Hello from JTS GO!";
    int body_len = (int)strlen(body);
    if (IS_STRING(server->handler)) {
        body = AS_CSTRING(server->handler);
        body_len = AS_STRING(server->handler)->length;
    }

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "JTS GO: WSAStartup failed\n");
        return false;
    }
#endif

    SOCKET server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == INVALID_SOCKET) {
        fprintf(stderr, "JTS GO: Failed to create socket\n");
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    /* Bind to the requested port, or any free port if the requested one is
       busy or unspecified (port <= 0 means "pick a free port starting at 8080"). */
    int requested_port = port;
    int start_port = (port <= 0) ? 8080 : port;
    int bound_port = -1;
    for (int try_port = start_port; try_port <= 65535; try_port++) {
        if (port_in_use(try_port)) continue;

        struct sockaddr_in address;
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = INADDR_ANY;
        address.sin_port = htons((unsigned short)try_port);

        if (bind(server_fd, (struct sockaddr*)&address, sizeof(address)) != SOCKET_ERROR) {
            bound_port = try_port;
            break;
        }

#ifdef _WIN32
        int bind_err = WSAGetLastError();
        if (bind_err != WSAEADDRINUSE) break;
#else
        int bind_err = errno;
        if (bind_err != EADDRINUSE) break;
#endif
    }

    if (bound_port < 0) {
        fprintf(stderr, "JTS GO: Failed to bind (no free port from %d up to 65535)\n", start_port);
        closesocket(server_fd);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }

    server->port = bound_port;
    port = bound_port;

    if (listen(server_fd, 10) == SOCKET_ERROR) {
        fprintf(stderr, "JTS GO: Failed to listen\n");
        closesocket(server_fd);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }

    printf("JTS GO HTTP Server running at http://localhost:%d\n", server->port);
    if (requested_port <= 0) {
        printf("(picked a free port)\n");
    } else if (server->port != requested_port) {
        printf("(port %d was in use, using free port %d)\n", requested_port, server->port);
    }
    printf("Press Ctrl+C to stop\n\n");
    fflush(stdout);

    server->running = true;

    while (server->running) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        SOCKET client_fd = accept(server_fd, (struct sockaddr*)&client_addr, &client_len);
        if (client_fd == INVALID_SOCKET) continue;

        char request[8192] = {0};
        int bytes_read = recv(client_fd, request, sizeof(request) - 1, 0);
        if (bytes_read <= 0) {
            closesocket(client_fd);
            continue;
        }

        char method[16] = {0};
        char path[256] = {0};
        sscanf(request, "%15s %255s", method, path);

        /* For POST/PUT/PATCH, read remaining body bytes after headers */
        if (STRCASECMP(method, "GET") != 0) {
            /* First ensure we have the header end */
            int total_read = bytes_read;
            while (!strstr(request, "\r\n\r\n") && total_read < (int)sizeof(request) - 1) {
                int n = recv(client_fd, request + total_read, sizeof(request) - total_read - 1, 0);
                if (n <= 0) break;
                total_read += n;
                request[total_read] = '\0';
            }
            /* Now read any remaining body bytes based on Content-Length */
            char* hdr_end = strstr(request, "\r\n\r\n");
            if (hdr_end) {
                int headers_len = (int)(hdr_end - request) + 4;
                /* Parse Content-Length from headers */
                char* cl = strstr(request, "Content-Length:");
                if (!cl) cl = strstr(request, "content-length:");
                if (!cl) cl = strstr(request, "CONTENT-LENGTH:");
                if (cl) {
                    cl += 15; /* skip "Content-Length:" */
                    while (*cl == ' ') cl++;
                    int content_length = atoi(cl);
                    int body_so_far = total_read - headers_len;
                    while (body_so_far < content_length && total_read < (int)sizeof(request) - 1) {
                        int n = recv(client_fd, request + total_read, sizeof(request) - total_read - 1, 0);
                        if (n <= 0) break;
                        total_read += n;
                        request[total_read] = '\0';
                        body_so_far = total_read - headers_len;
                    }
                }
            }
        }

        /* Extract the request body (everything after the blank line) */
        char* body_start = strstr(request, "\r\n\r\n");
        if (body_start) {
            body_start += 4;
            strncpy(g_http_body, body_start, sizeof(g_http_body) - 1);
            g_http_body[sizeof(g_http_body) - 1] = '\0';
        } else {
            g_http_body[0] = '\0';
        }
        strncpy(g_http_method, method, sizeof(g_http_method) - 1);
        g_http_method[sizeof(g_http_method) - 1] = '\0';
        strncpy(g_http_path, path, sizeof(g_http_path) - 1);
        g_http_path[sizeof(g_http_path) - 1] = '\0';

        const char* resp_body = body;
        int resp_body_len = body_len;
        int status_code = 200;
        const char* content_type = "text/html; charset=utf-8";

        for (int i = 0; i < server->route_count; i++) {
            HttpRoute* route = &server->routes[i];
            if (STRCASECMP(route->method, method) == 0 && strcmp(route->path, path) == 0) {
                if (IS_STRING(route->body)) {
                    resp_body = AS_CSTRING(route->body);
                    resp_body_len = AS_STRING(route->body)->length;
                } else if (IS_FUNCTION(route->body) || IS_CLOSURE(route->body)) {
                    Value out;
                    if (vm_invoke_http(route->body, 0, &out) && IS_STRING(out)) {
                        resp_body = AS_CSTRING(out);
                        resp_body_len = AS_STRING(out)->length;
                    } else {
                        resp_body = "handler returned non-string";
                        resp_body_len = (int)strlen(resp_body);
                    }
                } else {
                    resp_body = "Route handler returned non-string";
                    resp_body_len = (int)strlen(resp_body);
                }
                if (resp_body_len > 0 && resp_body[0] == '{') {
                    content_type = "application/json; charset=utf-8";
                }
                break;
            }
        }

        if (server->route_count == 0 && resp_body == body) {
            status_code = 200;
        } else if (resp_body == body && server->route_count > 0) {
            resp_body = "404 Not Found";
            resp_body_len = (int)strlen(resp_body);
            status_code = 404;
            content_type = "text/plain; charset=utf-8";
        }

        printf("[%d] %s %s\n", status_code, method, path);

        char header[512];
        int header_len = snprintf(header, sizeof(header),
            "HTTP/1.1 %d %s\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n"
            "\r\n", status_code,
            status_code == 200 ? "OK" : "Not Found",
            content_type, resp_body_len);

        send(client_fd, header, header_len, 0);
        send(client_fd, resp_body, resp_body_len, 0);
        closesocket(client_fd);
    }

    closesocket(server_fd);
#ifdef _WIN32
    WSACleanup();
#endif

    *result = VOID_VAL;
    return true;
#endif
}

static bool native_http_body(int arg_count, Value* args, Value* result) {
    *result = OBJ_VAL(copy_string(g_http_body, (int)strlen(g_http_body)));
    return true;
}

#ifndef __EMSCRIPTEN__
static bool jts_write_temp_body(const char* body, int len, char* out_path, size_t cap) {
#if defined(_WIN32)
    unsigned long pid = GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    snprintf(out_path, cap, "jts_http_body_%lu.tmp", pid);
    FILE* f = fopen(out_path, "wb");
    if (f == NULL) return false;
    if (len > 0 && fwrite(body, 1, (size_t)len, f) != (size_t)len) { fclose(f); remove(out_path); return false; }
    fclose(f);
    return true;
}

static bool jts_parse_curl_output(const char* buf, size_t len, int* status_out, const char** body_out, size_t* body_len_out) {
    if (len == 0) return false;
    size_t idx = (size_t)-1;
    for (size_t i = len; i > 0; i--) {
        if (buf[i - 1] == '\n') { idx = i - 1; break; }
    }
    if (idx == (size_t)-1 || idx + 1 >= len) return false;
    int status = 0;
    for (size_t i = idx + 1; i < len; i++) {
        if (buf[i] < '0' || buf[i] > '9') return false;
        status = status * 10 + (buf[i] - '0');
    }
    *status_out = status;
    *body_out = buf;
    *body_len_out = idx;
    return true;
}

#if defined(_WIN32)
static bool jts_run_curl(const char* url, const char* body_file, char** out_buf, size_t* out_len) {
    char curl_path[512];
    curl_path[0] = '\0';
    if (GetSystemDirectoryA(curl_path, (UINT)sizeof(curl_path)) > 0) {
        strncat(curl_path, "\\curl.exe", sizeof(curl_path) - strlen(curl_path) - 1);
        if (GetFileAttributesA(curl_path) == INVALID_FILE_ATTRIBUTES) curl_path[0] = '\0';
    }
    if (curl_path[0] == '\0') snprintf(curl_path, sizeof(curl_path), "curl.exe");
    char cmdline[8192];
    if (body_file != NULL) {
        snprintf(cmdline, sizeof(cmdline), "\"%s\" -s -S -L --max-time 15 -w \"\\n%%{http_code}\" -X POST --data-binary \"@%s\" \"%s\"",
                 curl_path, body_file, url);
    } else {
        snprintf(cmdline, sizeof(cmdline), "\"%s\" -s -S -L --max-time 15 -w \"\\n%%{http_code}\" \"%s\"",
                 curl_path, url);
    }
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE read_pipe = NULL, write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return false;
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        return false;
    }
    CloseHandle(write_pipe);
    size_t capacity = 65536, total = 0;
    char* buf = (char*)malloc(capacity);
    if (buf == NULL) { CloseHandle(read_pipe); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); return false; }
    for (;;) {
        if (total + 8192 > capacity) {
            capacity *= 2;
            char* grown = (char*)realloc(buf, capacity);
            if (grown == NULL) break;
            buf = grown;
        }
        DWORD got = 0;
        if (!ReadFile(read_pipe, buf + total, 8192, &got, NULL) || got == 0) break;
        total += got;
    }
    CloseHandle(read_pipe);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (exit_code != 0) { free(buf); return false; }
    *out_buf = buf;
    *out_len = total;
    return true;
}
#else
static char* jts_shell_quote(const char* s) {
    size_t len = strlen(s);
    char* out = (char*)malloc(len * 4 + 3);
    if (out == NULL) return NULL;
    char* o = out;
    *o++ = '\'';
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\'') { memcpy(o, "'\\''", 4); o += 4; }
        else *o++ = s[i];
    }
    *o++ = '\'';
    *o = '\0';
    return out;
}

static bool jts_run_curl(const char* url, const char* body_file, char** out_buf, size_t* out_len) {
    char* quoted_url = jts_shell_quote(url);
    char* quoted_file = body_file != NULL ? jts_shell_quote(body_file) : NULL;
    if (quoted_url == NULL || (body_file != NULL && quoted_file == NULL)) {
        free(quoted_url); free(quoted_file);
        return false;
    }
    char cmdline[8192];
    if (body_file != NULL) {
        snprintf(cmdline, sizeof(cmdline), "curl -s -S -L --max-time 15 -w '\\n%%{http_code}' -X POST --data-binary %s %s",
                 quoted_file, quoted_url);
    } else {
        snprintf(cmdline, sizeof(cmdline), "curl -s -S -L --max-time 15 -w '\\n%%{http_code}' %s", quoted_url);
    }
    free(quoted_url);
    free(quoted_file);
    FILE* pp = popen(cmdline, "r");
    if (pp == NULL) return false;
    size_t capacity = 65536, total = 0;
    char* buf = (char*)malloc(capacity);
    if (buf == NULL) { pclose(pp); return false; }
    for (;;) {
        if (total + 8192 > capacity) {
            capacity *= 2;
            char* grown = (char*)realloc(buf, capacity);
            if (grown == NULL) break;
            buf = grown;
        }
        size_t got = fread(buf + total, 1, 8192, pp);
        if (got == 0) break;
        total += got;
    }
    int rc = pclose(pp);
    if (rc != 0) { free(buf); return false; }
    *out_buf = buf;
    *out_len = total;
    return true;
}
#endif

static bool jts_https_via_curl(const char* url, int arg_count, Value* args, Value* result) {
    /* Reject URLs that could break out of command-line quoting. */
    for (const char* u = url; *u != '\0'; u++) {
        unsigned char c = (unsigned char)*u;
        if (*u == '"' || c <= ' ' || c == 127) {
            native_set_last_error("https_request(): invalid character in URL");
            fprintf(stderr, "JTS GO: https_request(): invalid character in URL\n");
            return false;
        }
    }
    const char* body_str = NULL;
    int body_len = 0;
    if (arg_count >= 2 && IS_STRING(args[1])) {
        body_str = AS_CSTRING(args[1]);
        body_len = AS_STRING(args[1])->length;
    }
    char body_path[512] = "";
    const char* body_file = NULL;
    if (body_str != NULL) {
        if (!jts_write_temp_body(body_str, body_len, body_path, sizeof(body_path))) {
            native_set_last_error("https_request(): cannot write request body temp file");
            fprintf(stderr, "JTS GO: https_request(): cannot write request body temp file\n");
            return false;
        }
        body_file = body_path;
    }
    char* out_buf = NULL;
    size_t out_len = 0;
    bool ok = jts_run_curl(url, body_file, &out_buf, &out_len);
    if (body_file != NULL) remove(body_path);
    if (!ok) {
        native_set_last_error("https_request(): TLS/network request failed for '%s'", url);
        fprintf(stderr, "JTS GO: https_request(): TLS/network request failed for '%s'\n", url);
        return false;
    }
    int status = 0;
    const char* body_out = NULL;
    size_t body_out_len = 0;
    if (!jts_parse_curl_output(out_buf, out_len, &status, &body_out, &body_out_len)) {
        free(out_buf);
        native_set_last_error("https_request(): malformed curl output for '%s'", url);
        fprintf(stderr, "JTS GO: https_request(): malformed curl output for '%s'\n", url);
        return false;
    }
    ObjList* result_list = new_list();
    list_append(result_list, NUMBER_VAL(status));
    list_append(result_list, OBJ_VAL(copy_string(body_out, (int)body_out_len)));
    free(out_buf);
    *result = OBJ_VAL(result_list);
    return true;
}
#endif

#ifdef __EMSCRIPTEN__
EM_JS(int, jts_fetch_js, (const char* url, const char* method, const char* body), {
    try {
        var xhr = new XMLHttpRequest();
        xhr.open(UTF8ToString(method), UTF8ToString(url), false);
        xhr.send(body ? UTF8ToString(body) : null);
        globalThis.__jts_fetch_status = xhr.status;
        globalThis.__jts_fetch_body = xhr.responseText || "";
        return 1;
    } catch (e) {
        return 0;
    }
});
EM_JS(int, jts_fetch_status_js, (), { return globalThis.__jts_fetch_status | 0; });
EM_JS(char*, jts_fetch_body_js, (), {
    var s = globalThis.__jts_fetch_body || "";
    var len = lengthBytesUTF8(s) + 1;
    var buf = _malloc(len);
    stringToUTF8(s, buf, len);
    return buf;
});
#endif

static bool native_http_request(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: http_request() expects at least 1 argument\n");
        return false;
    }
    if (!IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: http_request() argument must be a URL string\n");
        return false;
    }

#ifdef __EMSCRIPTEN__
    {
        const char* url = AS_CSTRING(args[0]);
        const char* method = "GET";
        const char* body = NULL;
        if (arg_count >= 2 && IS_STRING(args[1])) {
            method = "POST";
            body = AS_CSTRING(args[1]);
        }
        int ok = jts_fetch_js(url, method, body);
        if (!ok) {
            native_set_last_error("https_request(): fetch failed (network/CORS) for '%s'", url);
            fprintf(stderr, "JTS GO: https_request(): fetch failed (network/CORS) for '%s'\n", url);
            return false;
        }
        ObjList* result_list = new_list();
        list_append(result_list, NUMBER_VAL(jts_fetch_status_js()));
        char* body_str = jts_fetch_body_js();
        if (body_str != NULL) {
            list_append(result_list, OBJ_VAL(copy_string(body_str, (int)strlen(body_str))));
            free(body_str);
        } else {
            list_append(result_list, OBJ_VAL(copy_string("", 0)));
        }
        *result = OBJ_VAL(result_list);
        return true;
    }
#else
    const char* url = AS_CSTRING(args[0]);
    {
        bool is_https = true;
        const char* pfx = "https://";
        for (int i = 0; i < 8; i++) {
            char c = url[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != pfx[i]) { is_https = false; break; }
        }
        if (is_https) return jts_https_via_curl(url, arg_count, args, result);
    }

    char host[256] = {0};
    char path[256] = "/";
    int port = 80;

    const char* p = url;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) { p += 8; port = 443; }

    const char* slash = strchr(p, '/');
    const char* colon = strchr(p, ':');
    if (colon && (!slash || colon < slash)) {
        int hlen = (int)(colon - p);
        if (hlen > 255) hlen = 255;
        memcpy(host, p, hlen);
        host[hlen] = '\0';
        port = atoi(colon + 1);
        if (slash) strcpy(path, slash);
    } else {
        int hlen = slash ? (int)(slash - p) : (int)strlen(p);
        if (hlen > 255) hlen = 255;
        memcpy(host, p, hlen);
        host[hlen] = '\0';
        if (slash) strcpy(path, slash);
    }

#ifdef _WIN32
    WSADATA wsa;
    static bool wsa_initialized = false;
    if (!wsa_initialized) {
        WSAStartup(MAKEWORD(2, 2), &wsa);
        wsa_initialized = true;
    }
#endif

    SOCKET sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == INVALID_SOCKET) {
        fprintf(stderr, "JTS GO: Failed to create socket\n");
        return false;
    }

    struct sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons((unsigned short)port);

    struct hostent* he = gethostbyname(host);
    if (!he) {
        fprintf(stderr, "JTS GO: Cannot resolve host '%s'\n", host);
        closesocket(sock);
        return false;
    }
    memcpy(&server_addr.sin_addr, he->h_addr_list[0], he->h_length);

    if (connect(sock, (struct sockaddr*)&server_addr, sizeof(server_addr)) == SOCKET_ERROR) {
        fprintf(stderr, "JTS GO: Cannot connect to %s:%d\n", host, port);
        closesocket(sock);
        return false;
    }

    const char* method = "GET";
    const char* body_str = NULL;
    int body_len = 0;
    if (arg_count >= 2 && IS_STRING(args[1])) {
        method = "POST";
        body_str = AS_CSTRING(args[1]);
        body_len = AS_STRING(args[1])->length;
    }

    char* request_buf = (char*)malloc(8192);
    int req_len;
    if (body_str) {
        req_len = snprintf(request_buf, 8192,
            "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            path, host, body_len, body_str);
    } else {
        req_len = snprintf(request_buf, 8192,
            "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    }
    send(sock, request_buf, req_len, 0);
    free(request_buf);

    char* response = (char*)calloc(1, 65536);
    int total = 0;
    int n;
    while ((n = recv(sock, response + total, 65535 - total, 0)) > 0) {
        total += n;
    }
    closesocket(sock);

    int status_code = 200;
    {
        const char* sp = strchr(response, ' ');
        if (sp != NULL) { int v = atoi(sp + 1); if (v > 0) status_code = v; }
    }
    ObjList* result_list = new_list();
    list_append(result_list, NUMBER_VAL(status_code));

    char* body_start = strstr(response, "\r\n\r\n");
    if (body_start) {
        body_start += 4;
        int body_len2 = total - (int)(body_start - response);
        bool chunked = false;
        {
            const char* needle = "chunked";
            int nlen = 7;
            int hlen2 = (int)(body_start - 4 - response);
            for (int i = 0; i + nlen <= hlen2 && !chunked; i++) {
                bool m = true;
                for (int j = 0; j < nlen; j++) {
                    char c = response[i + j];
                    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                    if (c != needle[j]) { m = false; break; }
                }
                if (m) chunked = true;
            }
        }
        if (chunked) {
            char* decoded = (char*)malloc((size_t)body_len2 + 1);
            int dlen = 0;
            const char* p = body_start;
            const char* endp = body_start + body_len2;
            while (p < endp) {
                const char* line_end = strstr(p, "\r\n");
                if (line_end == NULL || line_end >= endp) break;
                long sz = strtol(p, NULL, 16);
                if (sz <= 0) break;
                const char* data = line_end + 2;
                if (data + sz > endp) sz = (long)(endp - data);
                memcpy(decoded + dlen, data, (size_t)sz);
                dlen += (int)sz;
                p = data + sz;
                if (p + 1 < endp && p[0] == '\r' && p[1] == '\n') p += 2;
                else break;
            }
            list_append(result_list, OBJ_VAL(copy_string(decoded, dlen)));
            free(decoded);
        } else {
            list_append(result_list, OBJ_VAL(copy_string(body_start, body_len2)));
        }
    } else {
        list_append(result_list, OBJ_VAL(copy_string("", 0)));
    }
    free(response);

    *result = OBJ_VAL(result_list);
    return true;
#endif
}

static bool native_sqrt(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: sqrt() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(sqrt(AS_NUMERIC(args[0])));
    return true;
}

static bool native_sin(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: sin() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(sin(AS_NUMERIC(args[0])));
    return true;
}

static bool native_cos(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: cos() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(cos(AS_NUMERIC(args[0])));
    return true;
}

static bool native_tan(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: tan() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(tan(AS_NUMERIC(args[0])));
    return true;
}

static bool native_log(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: log() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(log(AS_NUMERIC(args[0])));
    return true;
}

static bool native_exp(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: exp() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(exp(AS_NUMERIC(args[0])));
    return true;
}

static int cp_to_upper(int cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) return cp - 32;
    if (cp == 0xFF) return 0x178;
    if (cp >= 0x3B1 && cp <= 0x3C1) return cp - 32;
    if (cp == 0x3C2) return 0x3A3;
    if (cp >= 0x3C3 && cp <= 0x3CB) return cp - 32;
    if (cp >= 0x430 && cp <= 0x44F) return cp - 32;
    if (cp >= 0x450 && cp <= 0x45F) return cp - 0x50;
    return cp;
}

static int cp_to_lower(int cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;
    if (cp == 0x178) return 0xFF;
    if (cp >= 0x391 && cp <= 0x3A1) return cp + 32;
    if (cp >= 0x3A3 && cp <= 0x3AB) return cp + 32;
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40F) return cp + 0x50;
    return cp;
}

static bool native_upper(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: upper() expects 1 string argument\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int cap = str->length * 4 + 4;
    char* buf = ALLOCATE(char, cap);
    int pos = 0;
    for (int i = 0; i < str->length; ) {
        int clen; int cp = jts_utf8_decode(str->chars, str->length, i, &clen);
        if (cp < 0) cp = (unsigned char)str->chars[i];
        pos += jts_utf8_encode(buf + pos, cp_to_upper(cp));
        i += clen > 0 ? clen : 1;
    }
    buf[pos] = '\0';
    *result = OBJ_VAL(take_string(buf, pos));
    return true;
}

static bool native_lower(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: lower() expects 1 string argument\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int cap = str->length * 4 + 4;
    char* buf = ALLOCATE(char, cap);
    int pos = 0;
    for (int i = 0; i < str->length; ) {
        int clen; int cp = jts_utf8_decode(str->chars, str->length, i, &clen);
        if (cp < 0) cp = (unsigned char)str->chars[i];
        pos += jts_utf8_encode(buf + pos, cp_to_lower(cp));
        i += clen > 0 ? clen : 1;
    }
    buf[pos] = '\0';
    *result = OBJ_VAL(take_string(buf, pos));
    return true;
}

static bool native_trim(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: trim() expects 1 string argument\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int start = 0, end = str->length - 1;
    while (start < str->length && (str->chars[start] == ' ' || str->chars[start] == '\t' || str->chars[start] == '\n')) start++;
    while (end >= start && (str->chars[end] == ' ' || str->chars[end] == '\t' || str->chars[end] == '\n')) end--;
    if (start > end) {
        *result = OBJ_VAL(copy_string("", 0));
    } else {
        *result = OBJ_VAL(copy_string(&str->chars[start], end - start + 1));
    }
    return true;
}

static bool native_split(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: split() expects (string, delimiter)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* delim = AS_STRING(args[1]);
    ObjList* list = new_list();

    if (delim->length == 0) {
        for (int i = 0; i < str->length; ) {
            int clen; jts_utf8_decode(str->chars, str->length, i, &clen);
            if (clen <= 0) clen = 1;
            list_append(list, OBJ_VAL(copy_string(&str->chars[i], clen)));
            i += clen;
        }
    } else {
        int start = 0;
        for (int i = 0; i <= str->length - delim->length; i++) {
            if (memcmp(&str->chars[i], delim->chars, delim->length) == 0) {
                list_append(list, OBJ_VAL(copy_string(&str->chars[start], i - start)));
                start = i + delim->length;
                i = start - 1;
            }
        }
        list_append(list, OBJ_VAL(copy_string(&str->chars[start], str->length - start)));
    }

    *result = OBJ_VAL(list);
    return true;
}

static bool native_contains(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: contains() expects (string, substring)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* sub = AS_STRING(args[1]);
    bool found = false;
    if (sub->length <= str->length) {
        for (int i = 0; i <= str->length - sub->length; i++) {
            if (memcmp(&str->chars[i], sub->chars, sub->length) == 0) {
                found = true;
                break;
            }
        }
    }
    *result = BOOL_VAL(found);
    return true;
}

static bool native_replace(int arg_count, Value* args, Value* result) {
    if (arg_count != 3 || !IS_STRING(args[0]) || !IS_STRING(args[1]) || !IS_STRING(args[2])) {
        fprintf(stderr, "JTS GO: replace() expects (string, old, new)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* old = AS_STRING(args[1]);
    ObjString* new_str = AS_STRING(args[2]);
    char* buf = ALLOCATE(char, str->length * 2 + 1);
    int pos = 0;
    for (int i = 0; i < str->length;) {
        if (i <= str->length - old->length && memcmp(&str->chars[i], old->chars, old->length) == 0) {
            memcpy(buf + pos, new_str->chars, new_str->length);
            pos += new_str->length;
            i += old->length;
        } else {
            buf[pos++] = str->chars[i++];
        }
    }
    buf[pos] = '\0';
    *result = OBJ_VAL(take_string(buf, pos));
    return true;
}

static bool native_substring(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_STRING(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: substring() expects (string, start[, end])\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int cp_count = jts_utf8_count(str->chars, str->length);
    int start = (int)AS_NUMERIC(args[1]);
    int end = arg_count == 3 ? (int)AS_NUMERIC(args[2]) : cp_count;
    if (start < 0) start = 0;
    if (end > cp_count) end = cp_count;
    if (start >= end) {
        *result = OBJ_VAL(copy_string("", 0));
    } else {
        int bs = jts_utf8_offset(str->chars, str->length, start);
        int be = jts_utf8_offset(str->chars, str->length, end);
        if (bs < 0) bs = 0; if (be < 0) be = str->length;
        *result = OBJ_VAL(copy_string(&str->chars[bs], be - bs));
    }
    return true;
}

static bool native_starts_with(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: starts_with() expects (string, prefix)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* prefix = AS_STRING(args[1]);
    if (prefix->length > str->length) {
        *result = BOOL_VAL(false);
    } else {
        *result = BOOL_VAL(memcmp(str->chars, prefix->chars, prefix->length) == 0);
    }
    return true;
}

static bool native_ends_with(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: ends_with() expects (string, suffix)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* suffix = AS_STRING(args[1]);
    if (suffix->length > str->length) {
        *result = BOOL_VAL(false);
    } else {
        *result = BOOL_VAL(memcmp(&str->chars[str->length - suffix->length],
                                   suffix->chars, suffix->length) == 0);
    }
    return true;
}

static bool native_length(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: length() expects 1 argument\n");
        return false;
    }
    if (IS_STRING(args[0])) {
        ObjString* s = AS_STRING(args[0]);
        *result = NUMBER_VAL((double)jts_utf8_count(s->chars, s->length));
        return true;
    }
    if (IS_LIST(args[0])) {
        *result = NUMBER_VAL((double)AS_LIST(args[0])->count);
        return true;
    }
    fprintf(stderr, "JTS GO: length() argument must be a string or list\n");
    return false;
}

static bool native_remove(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: remove() expects (list, value)\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    for (int i = 0; i < list->count; i++) {
        if (values_equal(list->values[i], args[1])) {
            *result = list->values[i];
            for (int j = i; j < list->count - 1; j++) {
                list->values[j] = list->values[j + 1];
            }
            list->count--;
            return true;
        }
    }
    fprintf(stderr, "JTS GO: remove() value not found in list\n");
    return false;
}

static bool native_pop(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: pop() expects (list_or_dict[, key])\n");
        return false;
    }
    if (IS_DICT(args[0])) {
        return native_dict_pop(arg_count, args, result);
    }
    if (!IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: pop() first argument must be a list or dict\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    if (list->count == 0) {
        fprintf(stderr, "JTS GO: pop() from empty list\n");
        return false;
    }
    int index = list->count - 1;
    if (arg_count == 2 && IS_NUMERIC(args[1])) {
        index = (int)AS_NUMERIC(args[1]);
        if (index < 0) index = list->count + index;
        if (index < 0 || index >= list->count) {
            fprintf(stderr, "JTS GO: pop() index out of bounds\n");
            return false;
        }
    }
    *result = list->values[index];
    for (int i = index; i < list->count - 1; i++) {
        list->values[i] = list->values[i + 1];
    }
    list->count--;
    return true;
}

static bool native_sort(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: sort() expects 1 list argument\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    // Simple bubble sort
    for (int i = 0; i < list->count - 1; i++) {
        for (int j = 0; j < list->count - i - 1; j++) {
            if (IS_NUMERIC(list->values[j]) && IS_NUMERIC(list->values[j + 1])) {
                if (AS_NUMERIC(list->values[j]) > AS_NUMERIC(list->values[j + 1])) {
                    Value temp = list->values[j];
                    list->values[j] = list->values[j + 1];
                    list->values[j + 1] = temp;
                }
            }
        }
    }
    *result = args[0];
    return true;
}

static bool native_file_exists(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: file_exists() expects 1 string argument\n");
        return false;
    }
    FILE* f = fopen(AS_CSTRING(args[0]), "rb");
    if (f != NULL) {
        fclose(f);
        *result = BOOL_VAL(true);
    } else {
        *result = BOOL_VAL(false);
    }
    return true;
}

static bool native_read_file(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: read_file() expects 1 string argument\n");
        return false;
    }
    const char* path = AS_CSTRING(args[0]);
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        native_set_last_error("Cannot open file '%s'", path);
        fprintf(stderr, "JTS GO: Cannot open file '%s'\n", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = ALLOCATE(char, size + 1);
    size_t bytes_read = fread(buf, 1, size, f);
    buf[bytes_read] = '\0';
    fclose(f);
    *result = OBJ_VAL(take_string(buf, (int)bytes_read));
    return true;
}

static bool native_write_file(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: write_file() expects (filename, content)\n");
        return false;
    }
    const char* path = AS_CSTRING(args[0]);
    ObjString* content = AS_STRING(args[1]);
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        native_set_last_error("Cannot write to file '%s'", path);
        fprintf(stderr, "JTS GO: Cannot write to file '%s'\n", path);
        return false;
    }
    fwrite(content->chars, 1, content->length, f);
    fclose(f);
    *result = BOOL_VAL(true);
    return true;
}

static bool native_import_file(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: import() expects 1 string argument\n");
        return false;
    }
    const char* path = AS_CSTRING(args[0]);
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        native_set_last_error("Cannot open file '%s'", path);
        fprintf(stderr, "JTS GO: Cannot open file '%s'\n", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = ALLOCATE(char, size + 1);
    size_t bytes_read = fread(buf, 1, size, f);
    buf[bytes_read] = '\0';
    fclose(f);
    InterpretResult res = interpret_isolated(buf);
    free(buf);
    *result = BOOL_VAL(res == INTERPRET_OK);
    return (res == INTERPRET_OK);
}

static bool native_next(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_GENERATOR(args[0])) {
        fprintf(stderr, "JTS GO: next() expects 1 generator argument\n");
        return false;
    }
    ObjGenerator* gen = AS_GENERATOR(args[0]);
    InterpretResult res = vm_resume_generator(gen);
    if (res == INTERPRET_YIELD) {
        *result = pop();
        return true;
    } else if (res == INTERPRET_OK) {
        gen->exhausted = true;
        *result = pop();
        return true;
    } else {
        return false;
    }
}

static void path_join(char* out, size_t outsize, const char* dir, const char* rel) {
    if (dir == NULL || dir[0] == '\0') {
        snprintf(out, outsize, "%s", rel);
        return;
    }
    int dlen = (int)strlen(dir);
    if (dlen > 0 && (dir[dlen - 1] == '/' || dir[dlen - 1] == '\\')) {
        snprintf(out, outsize, "%s%s", dir, rel);
    } else {
        snprintf(out, outsize, "%s/%s", dir, rel);
    }
}

static bool file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return false;
    fclose(f);
    return true;
}

static bool resolve_scroll_path(const char* name, char* out, size_t outsize) {
    // name: "math" or "math.stats" -> try <root>/<rel>.jts and <root>/scrolls/<rel>.jts
    char rel[512];
    int rlen = 0;
    for (const char* p = name; *p; p++) {
        if (rlen < (int)sizeof(rel) - 1) rel[rlen++] = (*p == '.') ? '/' : *p;
    }
    rel[rlen] = '\0';

    char roots[8][1024];
    int n_roots = 0;
    if (vm.program_dir != NULL) {
        snprintf(roots[n_roots++], sizeof(roots[0]), "%s", vm.program_dir);
    }
    if (vm.install_dir != NULL) {
        // The binary typically lives in bin/ or bin/win32/, one or two levels
        // below the directory that holds scrolls/. Walk up a few levels so
        // `bring` works no matter where the binary was installed.
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s", vm.install_dir);
        for (int depth = 0;
             depth < 4 && n_roots < (int)(sizeof(roots) / sizeof(roots[0]));
             depth++) {
            size_t len = strlen(dir);
            while (len > 0 && (dir[len - 1] == '/' || dir[len - 1] == '\\')) {
                dir[--len] = '\0';
            }
            snprintf(roots[n_roots++], sizeof(roots[0]), "%s", dir);
            if (len == 0) break;
            char* slash = strrchr(dir, '/');
            char* bslash = strrchr(dir, '\\');
            char* last = (slash > bslash) ? slash : bslash;
            if (last == NULL) break;
            *last = '\0';
        }
    }
    snprintf(roots[n_roots++], sizeof(roots[0]), ""); // current working directory

    char candidate[1024];
    for (int i = 0; i < n_roots; i++) {
        path_join(candidate, sizeof(candidate), roots[i], rel);
        strncat(candidate, ".jts", sizeof(candidate) - strlen(candidate) - 1);
        if (file_exists(candidate)) {
            snprintf(out, outsize, "%s", candidate);
            return true;
        }
        char sub[1024];
        path_join(sub, sizeof(sub), roots[i], "scrolls");
        path_join(candidate, sizeof(candidate), sub, rel);
        strncat(candidate, ".jts", sizeof(candidate) - strlen(candidate) - 1);
        if (file_exists(candidate)) {
            snprintf(out, outsize, "%s", candidate);
            return true;
        }
    }
    return false;
}

static bool dict_get_str(ObjDict* dict, const char* key, Value* result) {
    return dict_get(dict, copy_string(key, (int)strlen(key)), result);
}

static void collect_new_globals(Table* before, ObjDict* exports) {
    for (int i = 0; i < vm.globals.capacity; i++) {
        Entry* e = &vm.globals.entries[i];
        if (e->key != NULL) {
            Value old;
            if (!table_get(before, e->key, &old)) {
                dict_set(exports, e->key, e->value);
            } else if (!values_equal(old, e->value)) {
                dict_set(exports, e->key, e->value);
            }
        }
    }
}

static void merge_exports(ObjDict* target, ObjDict* exports) {
    for (int i = 0; i < exports->entries.capacity; i++) {
        Entry* e = &exports->entries.entries[i];
        if (e->key != NULL) {
            dict_set(target, e->key, e->value);
        }
    }
}

static const char* NS_MARKER = "\x1fns";

static void mark_namespace(ObjDict* dict) {
    dict_set(dict, copy_string(NS_MARKER, 3), BOOL_VAL(true));
}

static bool is_namespace(ObjDict* dict) {
    Value v;
    return dict_get(dict, copy_string(NS_MARKER, 3), &v);
}

static bool attach_scroll_namespace(const char* name, ObjDict* exports) {
    // Split dotted name into segments
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", name);
    char* segs[32];
    int n = 0;
    char* p = buf;
    while (p != NULL && *p != '\0' && n < 32) {
        segs[n++] = p;
        char* dot = strchr(p, '.');
        if (dot == NULL) break;
        *dot = '\0';
        p = dot + 1;
    }
    if (n == 0) return false;

    ObjDict* current = NULL;
    for (int i = 0; i < n - 1; i++) {
        ObjString* key = copy_string(segs[i], (int)strlen(segs[i]));
        Value holder;
        if (i == 0) {
            if (table_get(&vm.globals, key, &holder) && IS_DICT(holder)) {
                current = AS_DICT(holder);
            } else {
                current = new_dict();
                mark_namespace(current);
                push(OBJ_VAL(current));
                table_set(&vm.globals, key, OBJ_VAL(current));
                pop();
            }
        } else {
            if (current != NULL && dict_get(current, key, &holder) && IS_DICT(holder)) {
                current = AS_DICT(holder);
            } else {
                ObjDict* newd = new_dict();
                mark_namespace(newd);
                push(OBJ_VAL(newd));
                if (current != NULL) dict_set(current, key, OBJ_VAL(newd));
                pop();
                current = newd;
            }
        }
    }

    ObjString* last = copy_string(segs[n - 1], (int)strlen(segs[n - 1]));
    if (current == NULL) {
        Value holder;
        if (table_get(&vm.globals, last, &holder) && IS_DICT(holder)) {
            merge_exports(AS_DICT(holder), exports);
        } else {
            push(OBJ_VAL(exports));
            table_set(&vm.globals, last, OBJ_VAL(exports));
            pop();
        }
    } else {
        dict_set(current, last, OBJ_VAL(exports));
    }
    return true;
}

static bool native_bring_scroll(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: bring() expects 1 string argument\n");
        return false;
    }
    const char* name = AS_CSTRING(args[0]);
    if (name[0] == '\0') {
        fprintf(stderr, "JTS GO: bring() scroll name cannot be empty\n");
        return false;
    }

    ObjString* key = copy_string(name, (int)strlen(name));
    Value dummy;
    if (table_get(&vm.scrolls_loaded, key, &dummy)) {
        *result = BOOL_VAL(true);
        return true; // already loaded
    }

    char path[1024];
    if (!resolve_scroll_path(name, path, sizeof(path))) {
        fprintf(stderr, "JTS GO: Cannot find scroll '%s'\n", name);
        return false;
    }

    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        fprintf(stderr, "JTS GO: Cannot open scroll '%s' at '%s'\n", name, path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = ALLOCATE(char, size + 1);
    size_t bytes_read = fread(buf, 1, size, f);
    buf[bytes_read] = '\0';
    fclose(f);

    Table before;
    init_table(&before);
    // Snapshot: copy keys set so far (cheap, capacity is small)
    if (vm.globals.capacity > 0) {
        before.capacity = vm.globals.capacity;
        before.count = vm.globals.count;
        before.entries = ALLOCATE(Entry, vm.globals.capacity);
        for (int i = 0; i < vm.globals.capacity; i++) {
            before.entries[i] = vm.globals.entries[i];
        }
    }

    InterpretResult res = interpret_isolated(buf);
    free(buf);

    ObjDict* exports = new_dict();
    mark_namespace(exports);
    push(OBJ_VAL(exports));
    collect_new_globals(&before, exports);
    free_table(&before);

    if (res == INTERPRET_OK) {
        if (!attach_scroll_namespace(name, exports)) {
            pop();
            fprintf(stderr, "JTS GO: Failed to attach scroll '%s'\n", name);
            return false;
        }
        table_set(&vm.scrolls_loaded, key, BOOL_VAL(true));
        pop();
        *result = BOOL_VAL(true);
        return true;
    } else {
        pop();
        *result = BOOL_VAL(false);
        return false;
    }
}

static bool native_range(int arg_count, Value* args, Value* result) {
    int start = 0, end = 0, step = 1;
    if (arg_count == 1) {
        if (!IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: range() expects number arguments\n"); return false; }
        end = (int)AS_NUMERIC(args[0]);
    } else if (arg_count == 2) {
        if (!IS_NUMERIC(args[0]) || !IS_NUMERIC(args[1])) { fprintf(stderr, "JTS GO: range() expects number arguments\n"); return false; }
        start = (int)AS_NUMERIC(args[0]);
        end = (int)AS_NUMERIC(args[1]);
    } else if (arg_count == 3) {
        if (!IS_NUMERIC(args[0]) || !IS_NUMERIC(args[1]) || !IS_NUMERIC(args[2])) { fprintf(stderr, "JTS GO: range() expects number arguments\n"); return false; }
        start = (int)AS_NUMERIC(args[0]);
        end = (int)AS_NUMERIC(args[1]);
        step = (int)AS_NUMERIC(args[2]);
        if (step == 0) { fprintf(stderr, "JTS GO: range() step cannot be zero\n"); return false; }
    } else {
        fprintf(stderr, "JTS GO: range() expects 1 to 3 arguments\n");
        return false;
    }
    ObjList* list = new_list();
    if (step > 0) {
        for (int i = start; i < end; i += step) list_append(list, NUMBER_VAL((double)i));
    } else {
        for (int i = start; i > end; i += step) list_append(list, NUMBER_VAL((double)i));
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_abs(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: abs() expects 1 number argument\n");
        return false;
    }
    *result = NUMBER_VAL(fabs(AS_NUMERIC(args[0])));
    return true;
}

static bool native_min(int arg_count, Value* args, Value* result) {
    ObjList* list = NULL;
    if (arg_count == 1 && IS_LIST(args[0])) {
        list = AS_LIST(args[0]);
        if (list->count == 0) { fprintf(stderr, "JTS GO: min() of empty list\n"); return false; }
        args = list->values;
        arg_count = list->count;
    }
    if (arg_count < 1) { fprintf(stderr, "JTS GO: min() expects at least 1 argument\n"); return false; }
    Value best = args[0];
    for (int i = 1; i < arg_count; i++) {
        bool less = false;
        if (IS_NUMERIC(best) && IS_NUMERIC(args[i])) {
            less = AS_NUMERIC(args[i]) < AS_NUMERIC(best);
        } else if (IS_STRING(best) && IS_STRING(args[i])) {
            less = AS_STRING(args[i])->length < AS_STRING(best)->length ||
                   (AS_STRING(args[i])->length == AS_STRING(best)->length &&
                    memcmp(AS_CSTRING(args[i]), AS_CSTRING(best), AS_STRING(best)->length) < 0);
        }
        if (less) best = args[i];
    }
    *result = best;
    return true;
}

static bool native_max(int arg_count, Value* args, Value* result) {
    ObjList* list = NULL;
    if (arg_count == 1 && IS_LIST(args[0])) {
        list = AS_LIST(args[0]);
        if (list->count == 0) { fprintf(stderr, "JTS GO: max() of empty list\n"); return false; }
        args = list->values;
        arg_count = list->count;
    }
    if (arg_count < 1) { fprintf(stderr, "JTS GO: max() expects at least 1 argument\n"); return false; }
    Value best = args[0];
    for (int i = 1; i < arg_count; i++) {
        bool greater = false;
        if (IS_NUMERIC(best) && IS_NUMERIC(args[i])) {
            greater = AS_NUMERIC(args[i]) > AS_NUMERIC(best);
        } else if (IS_STRING(best) && IS_STRING(args[i])) {
            greater = AS_STRING(args[i])->length > AS_STRING(best)->length ||
                      (AS_STRING(args[i])->length == AS_STRING(best)->length &&
                       memcmp(AS_CSTRING(args[i]), AS_CSTRING(best), AS_STRING(best)->length) > 0);
        }
        if (greater) best = args[i];
    }
    *result = best;
    return true;
}

static bool native_sum(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_LIST(args[0])) {
        fprintf(stderr, "JTS GO: sum() expects 1 list argument\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    double total = 0.0;
    for (int i = 0; i < list->count; i++) {
        if (IS_NUMERIC(list->values[i])) total += AS_NUMERIC(list->values[i]);
    }
    *result = NUMBER_VAL(total);
    return true;
}

static bool native_pow(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_NUMERIC(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: pow() expects 2 number arguments\n");
        return false;
    }
    *result = NUMBER_VAL(pow(AS_NUMERIC(args[0]), AS_NUMERIC(args[1])));
    return true;
}

static bool native_round(int arg_count, Value* args, Value* result) {
    if (arg_count < 1 || arg_count > 2 || !IS_NUMERIC(args[0])) {
        fprintf(stderr, "JTS GO: round() expects (number[, ndigits])\n");
        return false;
    }
    double x = AS_NUMERIC(args[0]);
    if (arg_count == 2) {
        if (!IS_NUMERIC(args[1])) { fprintf(stderr, "JTS GO: round() ndigits must be a number\n"); return false; }
        int digits = (int)AS_NUMERIC(args[1]);
        double factor = pow(10.0, digits);
        *result = NUMBER_VAL(round(x * factor) / factor);
    } else {
        *result = NUMBER_VAL(round(x));
    }
    return true;
}

static bool native_floor(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: floor() expects 1 number argument\n"); return false; }
    *result = NUMBER_VAL(floor(AS_NUMERIC(args[0])));
    return true;
}

static bool native_ceil(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: ceil() expects 1 number argument\n"); return false; }
    *result = NUMBER_VAL(ceil(AS_NUMERIC(args[0])));
    return true;
}

static bool native_rand(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: rand() expects 0 arguments\n"); return false; }
    *result = NUMBER_VAL((double)rand() / (double)RAND_MAX);
    return true;
}

static bool native_randint(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_NUMERIC(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: randint() expects 2 number arguments\n");
        return false;
    }
    int low = (int)AS_NUMERIC(args[0]);
    int high = (int)AS_NUMERIC(args[1]);
    if (high < low) { fprintf(stderr, "JTS GO: randint() max must be >= min\n"); return false; }
    *result = NUMBER_VAL((double)(low + rand() % (high - low + 1)));
    return true;
}

static bool native_seed(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: seed() expects 1 number argument\n"); return false; }
    srand((unsigned)AS_NUMERIC(args[0]));
    *result = VOID_VAL;
    return true;
}

static bool native_shuffle(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_LIST(args[0])) { fprintf(stderr, "JTS GO: shuffle() expects 1 list argument\n"); return false; }
    ObjList* list = AS_LIST(args[0]);
    for (int i = list->count - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        Value temp = list->values[i];
        list->values[i] = list->values[j];
        list->values[j] = temp;
    }
    *result = args[0];
    return true;
}

static bool native_int(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: int() expects 1 argument\n"); return false; }
    if (IS_NUMERIC(args[0])) {
        *result = NUMBER_VAL((double)(long long)AS_NUMERIC(args[0]));
        return true;
    }
    if (IS_STRING(args[0])) {
        char* end;
        double v = strtod(AS_CSTRING(args[0]), &end);
        if (*end != '\0') { fprintf(stderr, "JTS GO: int() invalid conversion from '%s'\n", AS_CSTRING(args[0])); return false; }
        *result = NUMBER_VAL((double)(long long)v);
        return true;
    }
    if (IS_BOOL(args[0])) {
        *result = NUMBER_VAL(AS_BOOL(args[0]) ? 1.0 : 0.0);
        return true;
    }
    fprintf(stderr, "JTS GO: int() argument must be a number, string, or boolean\n");
    return false;
}

static bool native_float(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: float() expects 1 argument\n"); return false; }
    if (IS_NUMERIC(args[0])) { *result = args[0]; return true; }
    if (IS_STRING(args[0])) {
        char* end;
        double v = strtod(AS_CSTRING(args[0]), &end);
        if (*end != '\0') { fprintf(stderr, "JTS GO: float() invalid conversion from '%s'\n", AS_CSTRING(args[0])); return false; }
        *result = NUMBER_VAL(v);
        return true;
    }
    if (IS_BOOL(args[0])) {
        *result = NUMBER_VAL(AS_BOOL(args[0]) ? 1.0 : 0.0);
        return true;
    }
    fprintf(stderr, "JTS GO: float() argument must be a number, string, or boolean\n");
    return false;
}

static bool native_bool(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: bool() expects 1 argument\n"); return false; }
    if (IS_VOID(args[0])) { *result = BOOL_VAL(false); return true; }
    if (IS_BOOL(args[0])) { *result = args[0]; return true; }
    if (IS_NUMERIC(args[0])) { *result = BOOL_VAL(AS_NUMERIC(args[0]) != 0.0); return true; }
    if (IS_STRING(args[0])) { *result = BOOL_VAL(AS_STRING(args[0])->length > 0); return true; }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_find(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: find() expects (string, substring)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    ObjString* sub = AS_STRING(args[1]);
    if (sub->length == 0) { *result = NUMBER_VAL(0); return true; }
    for (int i = 0; i <= str->length - sub->length; i++) {
        if (memcmp(&str->chars[i], sub->chars, sub->length) == 0) {
            *result = NUMBER_VAL((double)jts_utf8_count(str->chars, i));
            return true;
        }
    }
    *result = NUMBER_VAL(-1);
    return true;
}

static bool native_count(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) {
        fprintf(stderr, "JTS GO: count() expects (string_or_list, substring_or_value)\n");
        return false;
    }
    if (IS_STRING(args[0]) && IS_STRING(args[1])) {
        ObjString* str = AS_STRING(args[0]);
        ObjString* sub = AS_STRING(args[1]);
        int count = 0;
        if (sub->length == 0) {
            *result = NUMBER_VAL((double)(jts_utf8_count(str->chars, str->length) + 1));
            return true;
        }
        for (int i = 0; i <= str->length - sub->length; i++) {
            if (memcmp(&str->chars[i], sub->chars, sub->length) == 0) {
                count++;
                i += sub->length - 1;
            }
        }
        *result = NUMBER_VAL((double)count);
        return true;
    }
    if (IS_LIST(args[0])) {
        ObjList* list = AS_LIST(args[0]);
        int count = 0;
        for (int i = 0; i < list->count; i++) {
            if (values_equal(list->values[i], args[1])) count++;
        }
        *result = NUMBER_VAL((double)count);
        return true;
    }
    fprintf(stderr, "JTS GO: count() expects a string or list\n");
    return false;
}

static bool native_capitalize(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: capitalize() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    char* buf = ALLOCATE(char, str->length + 1);
    for (int i = 0; i < str->length; i++) {
        if (i == 0 && str->chars[i] >= 'a' && str->chars[i] <= 'z') {
            buf[i] = str->chars[i] - 32;
        } else if (i > 0 && str->chars[i] >= 'A' && str->chars[i] <= 'Z') {
            buf[i] = str->chars[i] + 32;
        } else {
            buf[i] = str->chars[i];
        }
    }
    buf[str->length] = '\0';
    *result = OBJ_VAL(take_string(buf, str->length));
    return true;
}

static bool native_title(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: title() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    char* buf = ALLOCATE(char, str->length + 1);
    bool new_word = true;
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            buf[i] = c;
            new_word = true;
        } else {
            if (new_word && c >= 'a' && c <= 'z') c -= 32;
            else if (!new_word && c >= 'A' && c <= 'Z') c += 32;
            buf[i] = c;
            new_word = false;
        }
    }
    buf[str->length] = '\0';
    *result = OBJ_VAL(take_string(buf, str->length));
    return true;
}

static bool native_swapcase(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: swapcase() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    char* buf = ALLOCATE(char, str->length + 1);
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (c >= 'a' && c <= 'z') buf[i] = c - 32;
        else if (c >= 'A' && c <= 'Z') buf[i] = c + 32;
        else buf[i] = c;
    }
    buf[str->length] = '\0';
    *result = OBJ_VAL(take_string(buf, str->length));
    return true;
}

static bool native_is_digit(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_digit() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    if (str->length == 0) { *result = BOOL_VAL(false); return true; }
    for (int i = 0; i < str->length; i++) {
        if (str->chars[i] < '0' || str->chars[i] > '9') { *result = BOOL_VAL(false); return true; }
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_is_alpha(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_alpha() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    if (str->length == 0) { *result = BOOL_VAL(false); return true; }
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) { *result = BOOL_VAL(false); return true; }
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_is_alnum(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_alnum() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    if (str->length == 0) { *result = BOOL_VAL(false); return true; }
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) { *result = BOOL_VAL(false); return true; }
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_is_space(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_space() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    if (str->length == 0) { *result = BOOL_VAL(false); return true; }
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') { *result = BOOL_VAL(false); return true; }
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_is_upper(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_upper() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    bool has_cased = false;
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (c >= 'a' && c <= 'z') { *result = BOOL_VAL(false); return true; }
        if (c >= 'A' && c <= 'Z') has_cased = true;
    }
    *result = BOOL_VAL(has_cased);
    return true;
}

static bool native_is_lower(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_lower() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    bool has_cased = false;
    for (int i = 0; i < str->length; i++) {
        char c = str->chars[i];
        if (c >= 'A' && c <= 'Z') { *result = BOOL_VAL(false); return true; }
        if (c >= 'a' && c <= 'z') has_cased = true;
    }
    *result = BOOL_VAL(has_cased);
    return true;
}

static bool native_zfill(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: zfill() expects (string, width)\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int width = (int)AS_NUMERIC(args[1]);
    if (width <= str->length) { *result = args[0]; return true; }
    char* buf = ALLOCATE(char, width + 1);
    memset(buf, '0', width);
    memcpy(buf + (width - str->length), str->chars, str->length);
    buf[width] = '\0';
    *result = OBJ_VAL(take_string(buf, width));
    return true;
}

static bool native_ljust(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_STRING(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: ljust() expects (string, width[, fill])\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int width = (int)AS_NUMERIC(args[1]);
    char fill = ' ';
    if (arg_count == 3) {
        if (!IS_STRING(args[2]) || AS_STRING(args[2])->length == 0) { fprintf(stderr, "JTS GO: ljust() fill must be a non-empty string\n"); return false; }
        fill = AS_STRING(args[2])->chars[0];
    }
    if (width <= str->length) { *result = args[0]; return true; }
    char* buf = ALLOCATE(char, width + 1);
    memcpy(buf, str->chars, str->length);
    memset(buf + str->length, fill, width - str->length);
    buf[width] = '\0';
    *result = OBJ_VAL(take_string(buf, width));
    return true;
}

static bool native_rjust(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_STRING(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: rjust() expects (string, width[, fill])\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int width = (int)AS_NUMERIC(args[1]);
    char fill = ' ';
    if (arg_count == 3) {
        if (!IS_STRING(args[2]) || AS_STRING(args[2])->length == 0) { fprintf(stderr, "JTS GO: rjust() fill must be a non-empty string\n"); return false; }
        fill = AS_STRING(args[2])->chars[0];
    }
    if (width <= str->length) { *result = args[0]; return true; }
    char* buf = ALLOCATE(char, width + 1);
    memset(buf, fill, width - str->length);
    memcpy(buf + (width - str->length), str->chars, str->length);
    buf[width] = '\0';
    *result = OBJ_VAL(take_string(buf, width));
    return true;
}

static bool native_center(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_STRING(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: center() expects (string, width[, fill])\n");
        return false;
    }
    ObjString* str = AS_STRING(args[0]);
    int width = (int)AS_NUMERIC(args[1]);
    char fill = ' ';
    if (arg_count == 3) {
        if (!IS_STRING(args[2]) || AS_STRING(args[2])->length == 0) { fprintf(stderr, "JTS GO: center() fill must be a non-empty string\n"); return false; }
        fill = AS_STRING(args[2])->chars[0];
    }
    if (width <= str->length) { *result = args[0]; return true; }
    int total_pad = width - str->length;
    int left = total_pad / 2;
    int right = total_pad - left;
    char* buf = ALLOCATE(char, width + 1);
    memset(buf, fill, width);
    memcpy(buf + left, str->chars, str->length);
    buf[width] = '\0';
    *result = OBJ_VAL(take_string(buf, width));
    return true;
}

static bool native_join(int arg_count, Value* args, Value* result) {
    /* Accept both join(separator, list) and join(list, separator) so the
       method form "-".join(xs) and the Python-style join(xs, "-") work. */
    Value sep_val = arg_count == 2 ? args[0] : VOID_VAL;
    Value list_val = arg_count == 2 ? args[1] : VOID_VAL;
    if (IS_LIST(sep_val) && IS_STRING(list_val)) {
        Value tmp = sep_val;
        sep_val = list_val;
        list_val = tmp;
    }
    if (arg_count != 2 || !IS_STRING(sep_val) || !IS_LIST(list_val)) {
        fprintf(stderr, "JTS GO: join() expects (separator, list) or (list, separator)\n");
        return false;
    }
    ObjString* sep = AS_STRING(sep_val);
    ObjList* list = AS_LIST(list_val);
    int total = 0;
    for (int i = 0; i < list->count; i++) {
        if (!IS_STRING(list->values[i])) {
            fprintf(stderr, "JTS GO: join() list elements must be strings\n");
            return false;
        }
        total += AS_STRING(list->values[i])->length;
        if (i > 0) total += sep->length;
    }
    char* buf = ALLOCATE(char, total + 1);
    int pos = 0;
    for (int i = 0; i < list->count; i++) {
        if (i > 0) {
            memcpy(buf + pos, sep->chars, sep->length);
            pos += sep->length;
        }
        ObjString* item = AS_STRING(list->values[i]);
        memcpy(buf + pos, item->chars, item->length);
        pos += item->length;
    }
    buf[pos] = '\0';
    *result = OBJ_VAL(take_string(buf, pos));
    return true;
}

static bool native_lstrip(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: lstrip() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    int start = 0;
    while (start < str->length && (str->chars[start] == ' ' || str->chars[start] == '\t' || str->chars[start] == '\n' || str->chars[start] == '\r')) start++;
    *result = OBJ_VAL(copy_string(&str->chars[start], str->length - start));
    return true;
}

static bool native_rstrip(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: rstrip() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    int end = str->length;
    while (end > 0 && (str->chars[end - 1] == ' ' || str->chars[end - 1] == '\t' || str->chars[end - 1] == '\n' || str->chars[end - 1] == '\r')) end--;
    *result = OBJ_VAL(copy_string(str->chars, end));
    return true;
}

static bool native_splitlines(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: splitlines() expects 1 string argument\n"); return false; }
    ObjString* str = AS_STRING(args[0]);
    ObjList* list = new_list();
    int start = 0;
    for (int i = 0; i < str->length; i++) {
        if (str->chars[i] == '\n') {
            int len = i - start;
            if (len > 0 && str->chars[i - 1] == '\r') len--;
            list_append(list, OBJ_VAL(copy_string(&str->chars[start], len)));
            start = i + 1;
        }
    }
    list_append(list, OBJ_VAL(copy_string(&str->chars[start], str->length - start)));
    *result = OBJ_VAL(list);
    return true;
}

static bool native_format(int arg_count, Value* args, Value* result) {
    if (arg_count < 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: format() expects (format_string, ...)\n");
        return false;
    }
    ObjString* fmt = AS_STRING(args[0]);
    char* buf = ALLOCATE(char, fmt->length * 8 + 1);
    int pos = 0;
    int arg_idx = 1;
    for (int i = 0; i < fmt->length; i++) {
        if (fmt->chars[i] == '{' && i + 1 < fmt->length && fmt->chars[i + 1] == '}') {
            if (arg_idx < arg_count) {
                ObjString* s = value_to_display_string(args[arg_idx++]);
                memcpy(buf + pos, s->chars, s->length);
                pos += s->length;
            }
            i++;
        } else if (fmt->chars[i] == '{') {
            int j = i + 1;
            while (j < fmt->length && fmt->chars[j] >= '0' && fmt->chars[j] <= '9') j++;
            if (j < fmt->length && fmt->chars[j] == '}') {
                int idx = atoi(&fmt->chars[i + 1]);
                if (idx + 1 < arg_count) {
                    ObjString* s = value_to_display_string(args[idx + 1]);
                    memcpy(buf + pos, s->chars, s->length);
                    pos += s->length;
                }
                i = j;
            } else {
                buf[pos++] = fmt->chars[i];
            }
        } else {
            buf[pos++] = fmt->chars[i];
        }
    }
    buf[pos] = '\0';
    *result = OBJ_VAL(take_string(buf, pos));
    return true;
}

static bool native_list_insert(int arg_count, Value* args, Value* result) {
    if (arg_count != 3 || !IS_LIST(args[0]) || !IS_NUMERIC(args[1])) {
        fprintf(stderr, "JTS GO: insert() expects (list, index, value)\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    int index = (int)AS_NUMERIC(args[1]);
    if (index < 0) index = list->count + index;
    if (index < 0) index = 0;
    if (index > list->count) index = list->count;
    list_append(list, VOID_VAL);
    for (int i = list->count - 1; i > index; i--) {
        list->values[i] = list->values[i - 1];
    }
    list->values[index] = args[2];
    *result = args[0];
    return true;
}

static bool native_list_extend(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_LIST(args[0]) || !IS_LIST(args[1])) {
        fprintf(stderr, "JTS GO: extend() expects (list, other_list)\n");
        return false;
    }
    ObjList* list = AS_LIST(args[0]);
    ObjList* other = AS_LIST(args[1]);
    for (int i = 0; i < other->count; i++) list_append(list, other->values[i]);
    *result = args[0];
    return true;
}

static bool native_list_clear(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: clear() expects 1 list or dict argument\n"); return false; }
    if (IS_LIST(args[0])) {
        AS_LIST(args[0])->count = 0;
    } else if (IS_DICT(args[0])) {
        for (int i = 0; i < AS_DICT(args[0])->entries.capacity; i++) {
            AS_DICT(args[0])->entries.entries[i].key = NULL;
        }
        AS_DICT(args[0])->entries.count = 0;
        AS_DICT(args[0])->entries.live = 0;
    } else {
        fprintf(stderr, "JTS GO: clear() argument must be a list or dict\n");
        return false;
    }
    *result = args[0];
    return true;
}

static bool native_list_index(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: index() expects (string_or_list, value)\n"); return false; }
    if (IS_STRING(args[0]) && IS_STRING(args[1])) {
        ObjString* str = AS_STRING(args[0]);
        ObjString* sub = AS_STRING(args[1]);
        if (sub->length == 0) { *result = NUMBER_VAL(0); return true; }
        for (int i = 0; i <= str->length - sub->length; i++) {
            if (memcmp(&str->chars[i], sub->chars, sub->length) == 0) {
                *result = NUMBER_VAL((double)i);
                return true;
            }
        }
        *result = NUMBER_VAL(-1);
        return true;
    }
    if (IS_LIST(args[0])) {
        ObjList* list = AS_LIST(args[0]);
        for (int i = 0; i < list->count; i++) {
            if (values_equal(list->values[i], args[1])) {
                *result = NUMBER_VAL((double)i);
                return true;
            }
        }
        *result = NUMBER_VAL(-1);
        return true;
    }
    fprintf(stderr, "JTS GO: index() expects a string or list\n");
    return false;
}

static bool native_list_reverse(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_LIST(args[0])) { fprintf(stderr, "JTS GO: reverse() expects 1 list argument\n"); return false; }
    ObjList* list = AS_LIST(args[0]);
    for (int i = 0, j = list->count - 1; i < j; i++, j--) {
        Value temp = list->values[i];
        list->values[i] = list->values[j];
        list->values[j] = temp;
    }
    *result = args[0];
    return true;
}

static bool native_list_copy(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_LIST(args[0])) { fprintf(stderr, "JTS GO: copy() expects 1 list argument\n"); return false; }
    ObjList* src = AS_LIST(args[0]);
    ObjList* copy = new_list();
    for (int i = 0; i < src->count; i++) list_append(copy, src->values[i]);
    *result = OBJ_VAL(copy);
    return true;
}

static bool native_list_convert(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: list() expects 1 argument (a string, set, tensor, or list)\n");
        return false;
    }
    ObjList* list = new_list();
    if (IS_STRING(args[0])) {
        ObjString* str = AS_STRING(args[0]);
        for (int i = 0; i < str->length; i++) {
            list_append(list, OBJ_VAL(copy_string(&str->chars[i], 1)));
        }
    } else if (IS_SET(args[0])) {
        ObjSet* src = AS_SET(args[0]);
        for (int i = 0; i < src->count; i++) list_append(list, src->values[i]);
    } else if (IS_TENSOR(args[0])) {
        ObjTensor* t = AS_TENSOR(args[0]);
        for (int i = 0; i < t->size; i++) list_append(list, NUMBER_VAL(t->data[i]));
    } else if (IS_LIST(args[0])) {
        ObjList* src = AS_LIST(args[0]);
        for (int i = 0; i < src->count; i++) list_append(list, src->values[i]);
    } else {
        fprintf(stderr, "JTS GO: list() expects a string, set, tensor, or list\n");
        return false;
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_set(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: set() expects 1 argument (a list)\n");
        return false;
    }
    ObjSet* set = new_set();
    if (IS_LIST(args[0])) {
        ObjList* list = AS_LIST(args[0]);
        for (int i = 0; i < list->count; i++) set_add(set, list->values[i]);
    } else if (IS_SET(args[0])) {
        ObjSet* src = AS_SET(args[0]);
        for (int i = 0; i < src->count; i++) set_add(set, src->values[i]);
    } else if (IS_STRING(args[0])) {
        ObjString* str = AS_STRING(args[0]);
        for (int i = 0; i < str->length; i++) {
            set_add(set, OBJ_VAL(copy_string(&str->chars[i], 1)));
        }
    } else {
        fprintf(stderr, "JTS GO: set() expects a list, set, or string\n");
        return false;
    }
    *result = OBJ_VAL(set);
    return true;
}

static bool native_set_add(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0])) { fprintf(stderr, "JTS GO: set_add() expects (set, value)\n"); return false; }
    set_add(AS_SET(args[0]), args[1]);
    *result = args[0];
    return true;
}

/* Method form: set.add(x) and dict.add(k, v). The compiler routes both here
   by name, so the receiver decides which container is being mutated. */
static bool native_add(int arg_count, Value* args, Value* result) {
    if (arg_count == 2 && IS_SET(args[0])) {
        set_add(AS_SET(args[0]), args[1]);
        *result = args[0];
        return true;
    }
    if (arg_count == 3 && IS_DICT(args[0])) {
        dict_set(AS_DICT(args[0]), AS_STRING(args[1]), args[2]);
        *result = args[0];
        return true;
    }
    fprintf(stderr, "JTS GO: add() expects (set, value) or (dict, key, value)\n");
    return false;
}

static bool native_set_remove(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0])) { fprintf(stderr, "JTS GO: set_remove() expects (set, value)\n"); return false; }
    set_remove(AS_SET(args[0]), args[1]);
    *result = args[0];
    return true;
}

static bool native_set_contains(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0])) { fprintf(stderr, "JTS GO: set_contains() expects (set, value)\n"); return false; }
    *result = BOOL_VAL(set_contains(AS_SET(args[0]), args[1]));
    return true;
}

static bool native_set_union(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0]) || !IS_SET(args[1])) { fprintf(stderr, "JTS GO: set_union() expects (set, set)\n"); return false; }
    ObjSet* out = new_set();
    ObjSet* a = AS_SET(args[0]);
    ObjSet* b = AS_SET(args[1]);
    for (int i = 0; i < a->count; i++) set_add(out, a->values[i]);
    for (int i = 0; i < b->count; i++) set_add(out, b->values[i]);
    *result = OBJ_VAL(out);
    return true;
}

static bool native_set_intersection(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0]) || !IS_SET(args[1])) { fprintf(stderr, "JTS GO: set_intersection() expects (set, set)\n"); return false; }
    ObjSet* out = new_set();
    ObjSet* a = AS_SET(args[0]);
    ObjSet* b = AS_SET(args[1]);
    for (int i = 0; i < a->count; i++) {
        if (set_contains(b, a->values[i])) set_add(out, a->values[i]);
    }
    *result = OBJ_VAL(out);
    return true;
}

static bool native_set_difference(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_SET(args[0]) || !IS_SET(args[1])) { fprintf(stderr, "JTS GO: set_difference() expects (set, set)\n"); return false; }
    ObjSet* out = new_set();
    ObjSet* a = AS_SET(args[0]);
    ObjSet* b = AS_SET(args[1]);
    for (int i = 0; i < a->count; i++) {
        if (!set_contains(b, a->values[i])) set_add(out, a->values[i]);
    }
    *result = OBJ_VAL(out);
    return true;
}

static bool native_dict_keys(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_DICT(args[0])) { fprintf(stderr, "JTS GO: keys() expects 1 dict argument\n"); return false; }
    ObjDict* dict = AS_DICT(args[0]);
    ObjList* list = new_list();
    for (int i = 0; i < dict->entries.capacity; i++) {
        if (dict->entries.entries[i].key != NULL) list_append(list, OBJ_VAL(dict->entries.entries[i].key));
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_dict_values(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_DICT(args[0])) { fprintf(stderr, "JTS GO: values() expects 1 dict argument\n"); return false; }
    ObjDict* dict = AS_DICT(args[0]);
    ObjList* list = new_list();
    for (int i = 0; i < dict->entries.capacity; i++) {
        if (dict->entries.entries[i].key != NULL) list_append(list, dict->entries.entries[i].value);
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_dict_items(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_DICT(args[0])) { fprintf(stderr, "JTS GO: items() expects 1 dict argument\n"); return false; }
    ObjDict* dict = AS_DICT(args[0]);
    ObjList* list = new_list();
    for (int i = 0; i < dict->entries.capacity; i++) {
        if (dict->entries.entries[i].key != NULL) {
            ObjList* pair = new_list();
            list_append(pair, OBJ_VAL(dict->entries.entries[i].key));
            list_append(pair, dict->entries.entries[i].value);
            list_append(list, OBJ_VAL(pair));
        }
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_dict_get(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_DICT(args[0])) {
        fprintf(stderr, "JTS GO: get() expects (dict, key[, default])\n");
        return false;
    }
    ObjDict* dict = AS_DICT(args[0]);
    if (IS_STRING(args[1])) {
        ObjString* key = AS_STRING(args[1]);
        Value value;
        if (dict_get(dict, key, &value)) {
            *result = value;
            return true;
        }
    }
    if (arg_count == 3) { *result = args[2]; return true; }
    *result = VOID_VAL;
    return true;
}

static bool native_dict_pop(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3 || !IS_DICT(args[0])) {
        fprintf(stderr, "JTS GO: pop() expects (dict, key[, default])\n");
        return false;
    }
    ObjDict* dict = AS_DICT(args[0]);
    if (IS_STRING(args[1])) {
        ObjString* key = AS_STRING(args[1]);
        Value value;
        if (dict_get(dict, key, &value)) {
            table_delete(&dict->entries, key);
            *result = value;
            return true;
        }
    }
    if (arg_count == 3) { *result = args[2]; return true; }
    *result = VOID_VAL;
    return true;
}

static bool native_dict_has(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_DICT(args[0])) { fprintf(stderr, "JTS GO: has() expects (dict, key)\n"); return false; }
    ObjDict* dict = AS_DICT(args[0]);
    if (IS_STRING(args[1])) {
        Value value;
        *result = BOOL_VAL(dict_get(dict, AS_STRING(args[1]), &value));
    } else {
        *result = BOOL_VAL(false);
    }
    return true;
}

static bool native_dict_update(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_DICT(args[0]) || !IS_DICT(args[1])) {
        fprintf(stderr, "JTS GO: update() expects (dict, other_dict)\n");
        return false;
    }
    ObjDict* dest = AS_DICT(args[0]);
    ObjDict* src = AS_DICT(args[1]);
    for (int i = 0; i < src->entries.capacity; i++) {
        if (src->entries.entries[i].key != NULL) {
            dict_set(dest, src->entries.entries[i].key, src->entries.entries[i].value);
        }
    }
    *result = args[0];
    return true;
}

static bool native_dict_clear(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_DICT(args[0])) { fprintf(stderr, "JTS GO: clear() expects 1 dict argument\n"); return false; }
    for (int i = 0; i < AS_DICT(args[0])->entries.capacity; i++) {
        AS_DICT(args[0])->entries.entries[i].key = NULL;
    }
    AS_DICT(args[0])->entries.count = 0;
    AS_DICT(args[0])->entries.live = 0;
    *result = args[0];
    return true;
}

static Value json_parse_value(const char** p);

static bool json_skip_ws(const char** p) {
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
    return **p != '\0';
}

static Value json_parse_string(const char** p) {
    (*p)++;
    char buf[4096];
    int pos = 0;
    while (**p && **p != '"') {
        if (**p == '\\') {
            (*p)++;
            char c = **p;
            switch (c) {
                case 'n': buf[pos++] = '\n'; break;
                case 't': buf[pos++] = '\t'; break;
                case 'r': buf[pos++] = '\r'; break;
                case '\\': buf[pos++] = '\\'; break;
                case '"': buf[pos++] = '"'; break;
                case '/': buf[pos++] = '/'; break;
                case 'b': buf[pos++] = '\b'; break;
                case 'f': buf[pos++] = '\f'; break;
                default: buf[pos++] = c; break;
            }
            (*p)++;
        } else {
            buf[pos++] = **p;
            (*p)++;
        }
    }
    if (**p) (*p)++;
    return OBJ_VAL(copy_string(buf, pos));
}

static Value json_parse_value(const char** p) {
    json_skip_ws(p);
    if (**p == '{') {
        (*p)++;
        ObjDict* dict = new_dict();
        json_skip_ws(p);
        if (**p == '}') { (*p)++; return OBJ_VAL(dict); }
        while (**p) {
            json_skip_ws(p);
            if (**p != '"') { (*p)++; break; }
            Value key = json_parse_string(p);
            json_skip_ws(p);
            if (**p == ':') (*p)++;
            Value val = json_parse_value(p);
            dict_set(dict, AS_STRING(key), val);
            json_skip_ws(p);
            if (**p == ',') { (*p)++; continue; }
            if (**p == '}') { (*p)++; break; }
            (*p)++;
        }
        return OBJ_VAL(dict);
    }
    if (**p == '[') {
        (*p)++;
        ObjList* list = new_list();
        json_skip_ws(p);
        if (**p == ']') { (*p)++; return OBJ_VAL(list); }
        while (**p) {
            list_append(list, json_parse_value(p));
            json_skip_ws(p);
            if (**p == ',') { (*p)++; continue; }
            if (**p == ']') { (*p)++; break; }
            (*p)++;
        }
        return OBJ_VAL(list);
    }
    if (**p == '"') return json_parse_string(p);
    if (**p == 't' && strncmp(*p, "true", 4) == 0) { *p += 4; return BOOL_VAL(true); }
    if (**p == 'f' && strncmp(*p, "false", 5) == 0) { *p += 5; return BOOL_VAL(false); }
    if (**p == 'n' && strncmp(*p, "null", 4) == 0) { *p += 4; return VOID_VAL; }
    if (**p == '-' || (**p >= '0' && **p <= '9')) {
        char* end;
        double v = strtod(*p, &end);
        if (end == *p) { (*p)++; return VOID_VAL; }
        *p = end;
        return NUMBER_VAL(v);
    }
    (*p)++;
    return VOID_VAL;
}

static bool native_json_parse(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: json_parse() expects 1 string argument\n");
        return false;
    }
    const char* p = AS_CSTRING(args[0]);
    *result = json_parse_value(&p);
    return true;
}

static void json_stringify_value(Value v, char* buf, int* pos, int depth) {
    if (depth > 64) return;
    if (IS_NUMERIC(v)) {
        ObjString* s = AS_STRING(number_to_string(AS_NUMERIC(v)));
        memcpy(buf + *pos, s->chars, s->length);
        *pos += s->length;
    } else if (IS_BOOL(v)) {
        if (AS_BOOL(v)) { memcpy(buf + *pos, "true", 4); *pos += 4; }
        else { memcpy(buf + *pos, "false", 5); *pos += 5; }
    } else if (IS_VOID(v)) {
        memcpy(buf + *pos, "null", 4);
        *pos += 4;
    } else if (IS_STRING(v)) {
        ObjString* s = AS_STRING(v);
        buf[(*pos)++] = '"';
        for (int i = 0; i < s->length; i++) {
            char c = s->chars[i];
            switch (c) {
                case '"': memcpy(buf + *pos, "\\\"", 2); *pos += 2; break;
                case '\\': memcpy(buf + *pos, "\\\\", 2); *pos += 2; break;
                case '\n': memcpy(buf + *pos, "\\n", 2); *pos += 2; break;
                case '\t': memcpy(buf + *pos, "\\t", 2); *pos += 2; break;
                case '\r': memcpy(buf + *pos, "\\r", 2); *pos += 2; break;
                default: buf[(*pos)++] = c; break;
            }
        }
        buf[(*pos)++] = '"';
    } else if (IS_LIST(v)) {
        ObjList* list = AS_LIST(v);
        buf[(*pos)++] = '[';
        for (int i = 0; i < list->count; i++) {
            if (i > 0) buf[(*pos)++] = ',';
            json_stringify_value(list->values[i], buf, pos, depth + 1);
        }
        buf[(*pos)++] = ']';
    } else if (IS_DICT(v)) {
        ObjDict* dict = AS_DICT(v);
        buf[(*pos)++] = '{';
        int written = 0;
        for (int i = 0; i < dict->entries.capacity; i++) {
            if (dict->entries.entries[i].key != NULL) {
                if (written > 0) buf[(*pos)++] = ',';
                json_stringify_value(OBJ_VAL(dict->entries.entries[i].key), buf, pos, depth + 1);
                buf[(*pos)++] = ':';
                json_stringify_value(dict->entries.entries[i].value, buf, pos, depth + 1);
                written++;
            }
        }
        buf[(*pos)++] = '}';
    } else {
        memcpy(buf + *pos, "null", 4);
        *pos += 4;
    }
}

static bool native_json_stringify(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) {
        fprintf(stderr, "JTS GO: json_stringify() expects 1 argument\n");
        return false;
    }
    char buf[65536];
    int pos = 0;
    json_stringify_value(args[0], buf, &pos, 0);
    buf[pos] = '\0';
    *result = OBJ_VAL(copy_string(buf, pos));
    return true;
}

static bool native_now(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: now() expects 0 arguments\n"); return false; }
    *result = NUMBER_VAL((double)time(NULL));
    return true;
}

static bool native_sleep(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: sleep() expects 1 number argument\n"); return false; }
    double secs = AS_NUMERIC(args[0]);
    /* Release the VM lock while sleeping so worker threads can run. */
    int saved_lock = vm_release_all();
#ifdef _WIN32
    Sleep((DWORD)(secs * 1000));
#else
    struct timespec ts;
    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1000000000);
    nanosleep(&ts, NULL);
#endif
    vm_reacquire_all(saved_lock);
    *result = VOID_VAL;
    return true;
}

static bool native_strftime(int arg_count, Value* args, Value* result) {
    if (arg_count < 1 || arg_count > 2 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: strftime() expects (format[, timestamp])\n");
        return false;
    }
    time_t t = time(NULL);
    if (arg_count == 2) {
        if (!IS_NUMERIC(args[1])) { fprintf(stderr, "JTS GO: strftime() timestamp must be a number\n"); return false; }
        t = (time_t)AS_NUMERIC(args[1]);
    }
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[256];
    const char* fmt = AS_CSTRING(args[0]);
    if (strcmp(fmt, "%s") == 0) {
        snprintf(buf, sizeof(buf), "%lld", (long long)t);
        *result = OBJ_VAL(copy_string(buf, (int)strlen(buf)));
        return true;
    }
    strftime(buf, sizeof(buf), fmt, &tmv);
    *result = OBJ_VAL(copy_string(buf, (int)strlen(buf)));
    return true;
}

static bool native_env(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: env() expects 1 string argument\n"); return false; }
    const char* val = getenv(AS_CSTRING(args[0]));
    if (val == NULL) { *result = VOID_VAL; return true; }
    *result = OBJ_VAL(copy_string(val, (int)strlen(val)));
    return true;
}

static bool native_args(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: args() expects 0 arguments\n"); return false; }
    ObjList* list = new_list();
    for (int i = 1; i < jts_argc; i++) {
        list_append(list, OBJ_VAL(copy_string(jts_argv[i], (int)strlen(jts_argv[i]))));
    }
    *result = OBJ_VAL(list);
    return true;
}

static bool native_exit(int arg_count, Value* args, Value* result) {
    int code = 0;
    if (arg_count > 1 || (arg_count == 1 && !IS_NUMERIC(args[0]))) {
        fprintf(stderr, "JTS GO: exit() expects 0 or 1 number argument\n");
        return false;
    }
    if (arg_count == 1) code = (int)AS_NUMERIC(args[0]);
    exit(code);
    return true;
}

static bool native_cwd(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: cwd() expects 0 arguments\n"); return false; }
    char buf[4096];
    if (GET_CWD(buf, sizeof(buf)) == NULL) {
        fprintf(stderr, "JTS GO: cwd() failed\n");
        return false;
    }
    *result = OBJ_VAL(copy_string(buf, (int)strlen(buf)));
    return true;
}

static int cmp_strp(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

static bool native_list_dir(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: list_dir() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    char** names = NULL;
    int count = 0, capacity = 0;
    bool ok = true;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    {
        char pattern[4096];
        snprintf(pattern, sizeof(pattern), "%s\\*", path);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) ok = false;
        else {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                if (count == capacity) { capacity = capacity < 16 ? 16 : capacity * 2; names = (char**)realloc(names, sizeof(char*) * (size_t)capacity); }
                size_t nl = strlen(fd.cFileName) + 1;
                names[count] = (char*)malloc(nl); memcpy(names[count], fd.cFileName, nl); count++;
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
#else
    {
        DIR* dir = opendir(path);
        if (dir == NULL) ok = false;
        else {
            struct dirent* ent;
            while ((ent = readdir(dir)) != NULL) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                if (count == capacity) { capacity = capacity < 16 ? 16 : capacity * 2; names = (char**)realloc(names, sizeof(char*) * (size_t)capacity); }
                size_t nl = strlen(ent->d_name) + 1;
                names[count] = (char*)malloc(nl); memcpy(names[count], ent->d_name, nl); count++;
            }
            closedir(dir);
        }
    }
#endif
    if (!ok) {
        native_set_last_error("Cannot list directory '%s'", path);
        fprintf(stderr, "JTS GO: Cannot list directory '%s'\n", path);
        for (int i = 0; i < count; i++) free(names[i]);
        free(names);
        return false;
    }
    if (count > 1) qsort(names, (size_t)count, sizeof(char*), cmp_strp);
    ObjList* list = new_list();
    for (int i = 0; i < count; i++) {
        list_append(list, OBJ_VAL(copy_string(names[i], (int)strlen(names[i]))));
        free(names[i]);
    }
    free(names);
    *result = OBJ_VAL(list);
    return true;
}

static bool native_is_dir(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: is_dir() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    bool isdir = false;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    DWORD attrs = GetFileAttributesA(path);
    isdir = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    isdir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
    *result = BOOL_VAL(isdir);
    return true;
}

static bool native_path_exists(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: path_exists() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    bool exists;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    exists = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    exists = stat(path, &st) == 0;
#endif
    *result = BOOL_VAL(exists);
    return true;
}

static bool native_make_dir(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: make_dir() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    bool ok;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    ok = CreateDirectoryA(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
#else
    ok = mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
    if (!ok) {
        native_set_last_error("Cannot create directory '%s'", path);
        fprintf(stderr, "JTS GO: Cannot create directory '%s'\n", path);
        return false;
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_remove_path(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: remove_path() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    bool ok = false;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        ok = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryA(path) : DeleteFileA(path);
    }
#else
    struct stat st;
    if (stat(path, &st) == 0) ok = S_ISDIR(st.st_mode) ? (rmdir(path) == 0) : (unlink(path) == 0);
#endif
    if (!ok) {
        native_set_last_error("Cannot remove path '%s'", path);
        fprintf(stderr, "JTS GO: Cannot remove path '%s'\n", path);
        return false;
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_file_size(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: file_size() expects 1 string argument\n"); return false; }
    const char* path = AS_CSTRING(args[0]);
    int64_t size = -1;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) {
        size = (int64_t)(((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow);
    }
#else
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) size = (int64_t)st.st_size;
#endif
    if (size < 0) {
        native_set_last_error("Cannot stat file '%s'", path);
        fprintf(stderr, "JTS GO: Cannot stat file '%s'\n", path);
        return false;
    }
    *result = INT_VAL(size);
    return true;
}

static bool native_time_ms(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: time_ms() expects 0 arguments\n"); return false; }
    int64_t ms;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    ms = (int64_t)(ticks / 10000ULL) - 11644473600000LL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
    *result = INT_VAL(ms);
    return true;
}

static bool native_clock_ms(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: clock_ms() expects 0 arguments\n"); return false; }
    int64_t ms;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    ms = (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
    *result = INT_VAL(ms);
    return true;
}

/* ---- C FFI (v1): load shared libraries, resolve symbols, call them.
   Calling convention: up to 4 integer/pointer args (strings pass their
   C char* pointer), int64 return for ffi_call_i, char* return for
   ffi_call_s. Not available in the browser (Emscripten) build. ---- */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#endif

#define JTS_FFI_MAX_LIBS 16
#define JTS_FFI_MAX_FUNCS 64
static void* ffi_libs[JTS_FFI_MAX_LIBS];
static void* ffi_funcs[JTS_FFI_MAX_FUNCS];
static int ffi_func_lib[JTS_FFI_MAX_FUNCS];

static int64_t ffi_arg_value(Value v) {
    if (IS_INT(v)) return AS_INT(v);
    if (IS_STRING(v)) return (int64_t)(uintptr_t)AS_CSTRING(v);
    if (IS_BOOL(v)) return AS_BOOL(v) ? 1 : 0;
    if (IS_NUMERIC(v)) return (int64_t)AS_NUMERIC(v);
    return 0;
}

static bool ffi_get_func(int arg_count, Value* args, void** out_fn, const char* fname) {
    if (!IS_INT(args[0]) && !IS_NUMERIC(args[0])) {
        native_set_last_error("%s() expects a function id number as first argument", fname);
        fprintf(stderr, "JTS GO: %s() expects a function id number as first argument\n", fname);
        return false;
    }
    int64_t id = IS_INT(args[0]) ? AS_INT(args[0]) : (int64_t)AS_NUMERIC(args[0]);
    if (id < 0 || id >= JTS_FFI_MAX_FUNCS || ffi_funcs[id] == NULL) {
        native_set_last_error("%s(): invalid function id %lld", fname, (long long)id);
        fprintf(stderr, "JTS GO: %s(): invalid function id %lld\n", fname, (long long)id);
        return false;
    }
    (void)arg_count;
    *out_fn = ffi_funcs[id];
    return true;
}

static bool native_ffi_load(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_STRING(args[0])) { fprintf(stderr, "JTS GO: ffi_load() expects 1 string argument\n"); return false; }
#ifdef __EMSCRIPTEN__
    (void)result;
    native_set_last_error("FFI is not available in the browser build");
    fprintf(stderr, "JTS GO: FFI is not available in the browser build\n");
    return false;
#else
    const char* path = AS_CSTRING(args[0]);
    int slot = -1;
    for (int i = 0; i < JTS_FFI_MAX_LIBS; i++) if (ffi_libs[i] == NULL) { slot = i; break; }
    if (slot < 0) {
        native_set_last_error("ffi_load(): too many open libraries");
        fprintf(stderr, "JTS GO: ffi_load(): too many open libraries\n");
        return false;
    }
    void* handle;
#if defined(_WIN32)
    handle = (void*)LoadLibraryA(path);
#else
    handle = dlopen(path, RTLD_NOW);
#endif
    if (handle == NULL) {
        native_set_last_error("ffi_load(): cannot load '%s'", path);
        fprintf(stderr, "JTS GO: ffi_load(): cannot load '%s'\n", path);
        return false;
    }
    ffi_libs[slot] = handle;
    *result = INT_VAL(slot);
    return true;
#endif
}

static bool native_ffi_func(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_NUMERIC(args[0]) || !IS_STRING(args[1])) { fprintf(stderr, "JTS GO: ffi_func() expects (library id, symbol name)\n"); return false; }
#ifdef __EMSCRIPTEN__
    (void)result;
    native_set_last_error("FFI is not available in the browser build");
    fprintf(stderr, "JTS GO: FFI is not available in the browser build\n");
    return false;
#else
    int64_t lib_id = IS_INT(args[0]) ? AS_INT(args[0]) : (int64_t)AS_NUMERIC(args[0]);
    const char* sym = AS_CSTRING(args[1]);
    if (lib_id < 0 || lib_id >= JTS_FFI_MAX_LIBS || ffi_libs[lib_id] == NULL) {
        native_set_last_error("ffi_func(): invalid library id %lld", (long long)lib_id);
        fprintf(stderr, "JTS GO: ffi_func(): invalid library id %lld\n", (long long)lib_id);
        return false;
    }
    int slot = -1;
    for (int i = 0; i < JTS_FFI_MAX_FUNCS; i++) if (ffi_funcs[i] == NULL) { slot = i; break; }
    if (slot < 0) {
        native_set_last_error("ffi_func(): too many resolved functions");
        fprintf(stderr, "JTS GO: ffi_func(): too many resolved functions\n");
        return false;
    }
    void* fn;
#if defined(_WIN32)
    fn = (void*)GetProcAddress((HMODULE)ffi_libs[lib_id], sym);
#else
    fn = dlsym(ffi_libs[lib_id], sym);
#endif
    if (fn == NULL) {
        native_set_last_error("ffi_func(): cannot find symbol '%s'", sym);
        fprintf(stderr, "JTS GO: ffi_func(): cannot find symbol '%s'\n", sym);
        return false;
    }
    ffi_funcs[slot] = fn;
    ffi_func_lib[slot] = (int)lib_id;
    *result = INT_VAL(slot);
    return true;
#endif
}

static bool native_ffi_call_i(int arg_count, Value* args, Value* result) {
    if (arg_count < 1 || arg_count > 5) { fprintf(stderr, "JTS GO: ffi_call_i() expects (func id[, a1, a2, a3, a4])\n"); return false; }
#ifdef __EMSCRIPTEN__
    (void)result;
    native_set_last_error("FFI is not available in the browser build");
    fprintf(stderr, "JTS GO: FFI is not available in the browser build\n");
    return false;
#else
    void* fnptr;
    if (!ffi_get_func(arg_count, args, &fnptr, "ffi_call_i")) return false;
    int64_t a[4] = {0, 0, 0, 0};
    for (int i = 1; i < arg_count && i < 5; i++) a[i - 1] = ffi_arg_value(args[i]);
    typedef int64_t (*FfiFnI)(int64_t, int64_t, int64_t, int64_t);
    int64_t ret = ((FfiFnI)fnptr)(a[0], a[1], a[2], a[3]);
    *result = INT_VAL(ret);
    return true;
#endif
}

static bool native_ffi_call_s(int arg_count, Value* args, Value* result) {
    if (arg_count < 1 || arg_count > 5) { fprintf(stderr, "JTS GO: ffi_call_s() expects (func id[, a1, a2, a3, a4])\n"); return false; }
#ifdef __EMSCRIPTEN__
    (void)result;
    native_set_last_error("FFI is not available in the browser build");
    fprintf(stderr, "JTS GO: FFI is not available in the browser build\n");
    return false;
#else
    void* fnptr;
    if (!ffi_get_func(arg_count, args, &fnptr, "ffi_call_s")) return false;
    int64_t a[4] = {0, 0, 0, 0};
    for (int i = 1; i < arg_count && i < 5; i++) a[i - 1] = ffi_arg_value(args[i]);
    typedef const char* (*FfiFnS)(int64_t, int64_t, int64_t, int64_t);
    const char* ret = ((FfiFnS)fnptr)(a[0], a[1], a[2], a[3]);
    if (ret == NULL) *result = VOID_VAL;
    else *result = OBJ_VAL(copy_string(ret, (int)strlen(ret)));
    return true;
#endif
}

static bool native_ffi_free(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: ffi_free() expects 1 library id argument\n"); return false; }
#ifdef __EMSCRIPTEN__
    (void)result;
    native_set_last_error("FFI is not available in the browser build");
    fprintf(stderr, "JTS GO: FFI is not available in the browser build\n");
    return false;
#else
    int64_t lib_id = IS_INT(args[0]) ? AS_INT(args[0]) : (int64_t)AS_NUMERIC(args[0]);
    if (lib_id < 0 || lib_id >= JTS_FFI_MAX_LIBS || ffi_libs[lib_id] == NULL) {
        native_set_last_error("ffi_free(): invalid library id %lld", (long long)lib_id);
        fprintf(stderr, "JTS GO: ffi_free(): invalid library id %lld\n", (long long)lib_id);
        return false;
    }
    for (int i = 0; i < JTS_FFI_MAX_FUNCS; i++) {
        if (ffi_func_lib[i] == (int)lib_id) { ffi_funcs[i] = NULL; ffi_func_lib[i] = -1; }
    }
#if defined(_WIN32)
    FreeLibrary((HMODULE)ffi_libs[lib_id]);
#else
    dlclose(ffi_libs[lib_id]);
#endif
    ffi_libs[lib_id] = NULL;
    *result = BOOL_VAL(true);
    return true;
#endif
}

/* ---- Typed errors: error_new(type, message) builds a dict error value
   {"type": ..., "message": ...} to throw/catch; error_type/error_message
   also work on plain string errors (type "RuntimeError"). ---- */
static bool native_error_new(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[0]) || !IS_STRING(args[1])) {
        fprintf(stderr, "JTS GO: error_new() expects (type string, message string)\n");
        return false;
    }
    ObjDict* dict = new_dict();
    dict_set(dict, copy_string("type", 4), args[0]);
    dict_set(dict, copy_string("message", 7), args[1]);
    *result = OBJ_VAL(dict);
    return true;
}

static bool native_error_type(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: error_type() expects 1 argument\n"); return false; }
    if (IS_DICT(args[0])) {
        Value t;
        if (dict_get(AS_DICT(args[0]), copy_string("type", 4), &t) && IS_STRING(t)) {
            *result = t;
            return true;
        }
    }
    if (IS_STRING(args[0])) {
        *result = OBJ_VAL(copy_string("RuntimeError", 12));
        return true;
    }
    *result = OBJ_VAL(copy_string("Error", 5));
    return true;
}

static bool native_error_message(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: error_message() expects 1 argument\n"); return false; }
    if (IS_DICT(args[0])) {
        Value m;
        if (dict_get(AS_DICT(args[0]), copy_string("message", 7), &m)) {
            *result = m;
            return true;
        }
    }
    if (IS_STRING(args[0])) {
        *result = args[0];
        return true;
    }
    *result = OBJ_VAL(value_to_display_string(args[0]));
    return true;
}

/* ---- Atomics: shared int64 cells safe to update from any thread.
   Implemented with platform atomic builtins (no <stdatomic.h>, which
   MSVC does not enable): Interlocked* on Windows, __atomic_* elsewhere. ---- */
#define JTS_MAX_ATOMICS 256
static int64_t jts_atomics[JTS_MAX_ATOMICS];
static bool jts_atomic_used[JTS_MAX_ATOMICS];

static int64_t jts_atomic_load64(int64_t* cell) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    return InterlockedExchangeAdd64(cell, 0);
#else
    return __atomic_load_n(cell, __ATOMIC_SEQ_CST);
#endif
}
static void jts_atomic_store64(int64_t* cell, int64_t v) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    InterlockedExchange64(cell, v);
#else
    __atomic_store_n(cell, v, __ATOMIC_SEQ_CST);
#endif
}
static int64_t jts_atomic_add64(int64_t* cell, int64_t delta) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    return InterlockedExchangeAdd64(cell, delta);
#else
    return __atomic_fetch_add(cell, delta, __ATOMIC_SEQ_CST);
#endif
}

static bool jts_atomic_slot(Value v, const char* fname, int* out) {
    if (!IS_NUMERIC(v)) {
        native_set_last_error("%s() expects an atomic id number", fname);
        fprintf(stderr, "JTS GO: %s() expects an atomic id number\n", fname);
        return false;
    }
    int64_t id = IS_INT(v) ? AS_INT(v) : (int64_t)AS_NUMERIC(v);
    if (id < 0 || id >= JTS_MAX_ATOMICS || !jts_atomic_used[id]) {
        native_set_last_error("%s(): invalid atomic id %lld", fname, (long long)id);
        fprintf(stderr, "JTS GO: %s(): invalid atomic id %lld\n", fname, (long long)id);
        return false;
    }
    *out = (int)id;
    return true;
}

static int64_t jts_value_to_int64(Value v) {
    if (IS_INT(v)) return AS_INT(v);
    if (IS_NUMERIC(v)) return (int64_t)AS_NUMERIC(v);
    if (IS_BOOL(v)) return AS_BOOL(v) ? 1 : 0;
    return 0;
}

static bool native_atomic_new(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: atomic_new() expects 1 argument\n"); return false; }
    int slot = -1;
    for (int i = 0; i < JTS_MAX_ATOMICS; i++) if (!jts_atomic_used[i]) { slot = i; break; }
    if (slot < 0) {
        native_set_last_error("atomic_new(): too many atomics");
        fprintf(stderr, "JTS GO: atomic_new(): too many atomics\n");
        return false;
    }
    jts_atomic_store64(&jts_atomics[slot], jts_value_to_int64(args[0]));
    jts_atomic_used[slot] = true;
    *result = INT_VAL(slot);
    return true;
}

static bool native_atomic_get(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: atomic_get() expects 1 argument\n"); return false; }
    int id; if (!jts_atomic_slot(args[0], "atomic_get", &id)) return false;
    *result = INT_VAL(jts_atomic_load64(&jts_atomics[id]));
    return true;
}

static bool native_atomic_set(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: atomic_set() expects 2 arguments\n"); return false; }
    int id; if (!jts_atomic_slot(args[0], "atomic_set", &id)) return false;
    int64_t v = jts_value_to_int64(args[1]);
    jts_atomic_store64(&jts_atomics[id], v);
    *result = INT_VAL(v);
    return true;
}

static bool native_atomic_add(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: atomic_add() expects 2 arguments\n"); return false; }
    int id; if (!jts_atomic_slot(args[0], "atomic_add", &id)) return false;
    int64_t delta = jts_value_to_int64(args[1]);
    *result = INT_VAL(jts_atomic_add64(&jts_atomics[id], delta) + delta);
    return true;
}

static bool native_atomic_inc(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: atomic_inc() expects 1 argument\n"); return false; }
    int id; if (!jts_atomic_slot(args[0], "atomic_inc", &id)) return false;
    *result = INT_VAL(jts_atomic_add64(&jts_atomics[id], 1) + 1);
    return true;
}

static bool native_atomic_dec(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: atomic_dec() expects 1 argument\n"); return false; }
    int id; if (!jts_atomic_slot(args[0], "atomic_dec", &id)) return false;
    *result = INT_VAL(jts_atomic_add64(&jts_atomics[id], -1) - 1);
    return true;
}

/* ---- Threads (GIL-style): worker OS threads run JTS code only while
   holding the VM lock (see vm.c). The lock is released by sleep(),
   thread_yield() and thread_join(), so workers progress at those
   points. In the browser build spawn runs the task synchronously. ---- */
#define JTS_MAX_THREADS 32

typedef struct {
    Value closure;
    Value* args;
    int arg_count;
    Value result;
    bool has_result;
    bool active;
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    HANDLE handle;
#elif !defined(__EMSCRIPTEN__)
    pthread_t pthread_handle;
#endif
} JtsThreadSlot;

static JtsThreadSlot jts_threads[JTS_MAX_THREADS];

void jts_gc_mark_extra(void) {
    for (int i = 0; i < JTS_MAX_THREADS; i++) {
        if (!jts_threads[i].active) continue;
        jts_gc_mark_value(jts_threads[i].closure);
        for (int a = 0; a < jts_threads[i].arg_count; a++) {
            jts_gc_mark_value(jts_threads[i].args[a]);
        }
        if (jts_threads[i].has_result) jts_gc_mark_value(jts_threads[i].result);
    }
}

static void jts_thread_run_slot(int slot) {
    JtsThreadSlot* s = &jts_threads[slot];
    vm_lock();
    Value out = VOID_VAL;
    bool ok = vm_invoke_with_args(s->closure, s->args, s->arg_count, &out);
    if (ok) {
        s->result = out;
        s->has_result = true;
    }
    vm_unlock();
}

#ifndef __EMSCRIPTEN__
#if defined(_WIN32)
static DWORD WINAPI jts_thread_runner_win(LPVOID param) {
    jts_thread_run_slot((int)(intptr_t)param);
    return 0;
}
#else
static void* jts_thread_runner_posix(void* param) {
    jts_thread_run_slot((int)(intptr_t)param);
    return NULL;
}
#endif
#endif

static bool native_thread_spawn(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) { fprintf(stderr, "JTS GO: thread_spawn() expects (function[, args...])\n"); return false; }
    if (!IS_CLOSURE(args[0]) && !IS_FUNCTION(args[0])) {
        native_set_last_error("thread_spawn() expects a JTS function as first argument");
        fprintf(stderr, "JTS GO: thread_spawn() expects a JTS function as first argument\n");
        return false;
    }
    int slot = -1;
    for (int i = 0; i < JTS_MAX_THREADS; i++) if (!jts_threads[i].active) { slot = i; break; }
    if (slot < 0) {
        native_set_last_error("thread_spawn(): too many threads");
        fprintf(stderr, "JTS GO: thread_spawn(): too many threads\n");
        return false;
    }
    JtsThreadSlot* s = &jts_threads[slot];
    s->closure = args[0];
    s->arg_count = arg_count - 1;
    s->args = NULL;
    if (s->arg_count > 0) {
        s->args = (Value*)malloc(sizeof(Value) * (size_t)s->arg_count);
        if (s->args == NULL) {
            native_set_last_error("thread_spawn(): out of memory");
            fprintf(stderr, "JTS GO: thread_spawn(): out of memory\n");
            return false;
        }
        for (int i = 0; i < s->arg_count; i++) s->args[i] = args[i + 1];
    }
    s->result = VOID_VAL;
    s->has_result = false;
    s->active = true;
#ifdef __EMSCRIPTEN__
    /* No OS threads in the browser: run the task now, join returns its result. */
    jts_thread_run_slot(slot);
#else
#if defined(_WIN32)
    s->handle = CreateThread(NULL, 0, jts_thread_runner_win, (LPVOID)(intptr_t)slot, 0, NULL);
    if (s->handle == NULL) {
        native_set_last_error("thread_spawn(): failed to create OS thread");
        fprintf(stderr, "JTS GO: thread_spawn(): failed to create OS thread\n");
        free(s->args); s->args = NULL; s->active = false;
        return false;
    }
#else
    if (pthread_create(&s->pthread_handle, NULL, jts_thread_runner_posix, (void*)(intptr_t)slot) != 0) {
        native_set_last_error("thread_spawn(): failed to create OS thread");
        fprintf(stderr, "JTS GO: thread_spawn(): failed to create OS thread\n");
        free(s->args); s->args = NULL; s->active = false;
        return false;
    }
#endif
#endif
    *result = INT_VAL(slot);
    return true;
}

static bool native_thread_join(int arg_count, Value* args, Value* result) {
    if (arg_count != 1 || !IS_NUMERIC(args[0])) { fprintf(stderr, "JTS GO: thread_join() expects 1 thread id argument\n"); return false; }
    int64_t id = IS_INT(args[0]) ? AS_INT(args[0]) : (int64_t)AS_NUMERIC(args[0]);
    if (id < 0 || id >= JTS_MAX_THREADS || !jts_threads[id].active) {
        native_set_last_error("thread_join(): invalid or already-joined thread id %lld", (long long)id);
        fprintf(stderr, "JTS GO: thread_join(): invalid or already-joined thread id %lld\n", (long long)id);
        return false;
    }
    JtsThreadSlot* s = &jts_threads[id];
#ifndef __EMSCRIPTEN__
    int saved_lock = vm_release_all();
#if defined(_WIN32)
    WaitForSingleObject(s->handle, INFINITE);
    CloseHandle(s->handle);
    s->handle = NULL;
#else
    pthread_join(s->pthread_handle, NULL);
#endif
    vm_reacquire_all(saved_lock);
#endif
    *result = s->has_result ? s->result : VOID_VAL;
    free(s->args);
    s->args = NULL;
    s->arg_count = 0;
    s->closure = VOID_VAL;
    s->result = VOID_VAL;
    s->has_result = false;
    s->active = false;
    return true;
}

static bool native_thread_yield(int arg_count, Value* args, Value* result) {
    if (arg_count != 0) { fprintf(stderr, "JTS GO: thread_yield() expects 0 arguments\n"); return false; }
    int saved_lock = vm_release_all();
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    SwitchToThread();
#elif !defined(__EMSCRIPTEN__)
    sched_yield();
#endif
    vm_reacquire_all(saved_lock);
    *result = VOID_VAL;
    return true;
}

/* ---- Typed containers (generics-style v1) ----
   Containers are dicts carrying internal metadata:
     typed_list: {"\x1ftyped": elem, "\x1fitems": ObjList}
     typed_dict: {"\x1ftyped": elem, "\x1fmap": ObjDict}
     typed_set:  {"\x1ftyped": elem, "\x1fset": ObjSet}
   elem is one of "int", "number", "string", "bool", "any".
   Element type mismatches are catchable errors. */
static const char* jts_value_type_name(Value v) {
    if (IS_STRING(v)) return "string";
    if (IS_INT(v)) return "integer";
    if (IS_NUMBER(v)) return "number";
    if (IS_BOOL(v)) return "boolean";
    if (IS_VOID(v)) return "void";
    if (IS_LIST(v)) return "list";
    if (IS_DICT(v)) return "dict";
    if (IS_SET(v)) return "set";
    if (IS_FUNCTION(v) || IS_CLOSURE(v)) return "function";
    if (IS_CLASS(v)) return "class";
    if (IS_INSTANCE(v)) return "instance";
    if (IS_TENSOR(v)) return "tensor";
    if (IS_MATRIX(v)) return "matrix";
    return "object";
}

static bool jts_typed_elem_ok(const char* elem, Value v) {
    if (strcmp(elem, "any") == 0) return true;
    if (strcmp(elem, "int") == 0) {
        if (IS_INT(v)) return true;
        if (IS_NUMBER(v)) {
            double d = AS_NUMBER(v);
            return d == floor(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0;
        }
        return false;
    }
    if (strcmp(elem, "number") == 0) return IS_NUMERIC(v);
    if (strcmp(elem, "string") == 0) return IS_STRING(v);
    if (strcmp(elem, "bool") == 0) return IS_BOOL(v);
    return false;
}

static bool jts_typed_elem_valid(const char* elem) {
    return strcmp(elem, "int") == 0 || strcmp(elem, "number") == 0 ||
           strcmp(elem, "string") == 0 || strcmp(elem, "bool") == 0 ||
           strcmp(elem, "any") == 0;
}

static bool jts_typed_mismatch(const char* fname, const char* elem, Value v) {
    native_set_last_error("%s(): expected %s value but got %s", fname, elem, jts_value_type_name(v));
    fprintf(stderr, "JTS GO: %s(): expected %s value but got %s\n", fname, elem, jts_value_type_name(v));
    return false;
}

static bool jts_typed_container(Value cont, const char* fname, const char** elem_out) {
    if (!IS_DICT(cont)) {
        native_set_last_error("%s(): expected a typed container", fname);
        fprintf(stderr, "JTS GO: %s(): expected a typed container\n", fname);
        return false;
    }
    Value t;
    if (!dict_get(AS_DICT(cont), copy_string("\x1ftyped", 6), &t) || !IS_STRING(t)) {
        native_set_last_error("%s(): expected a typed container", fname);
        fprintf(stderr, "JTS GO: %s(): expected a typed container\n", fname);
        return false;
    }
    *elem_out = AS_CSTRING(t);
    return true;
}

static bool jts_typed_make(int arg_count, Value* args, Value* result,
                           const char* fname, const char* inner_key, Obj* inner) {
    if (arg_count != 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "JTS GO: %s() expects 1 element-type string argument\n", fname);
        return false;
    }
    const char* elem = AS_CSTRING(args[0]);
    if (!jts_typed_elem_valid(elem)) {
        native_set_last_error("%s(): element type must be 'int', 'number', 'string', 'bool', or 'any'", fname);
        fprintf(stderr, "JTS GO: %s(): element type must be 'int', 'number', 'string', 'bool', or 'any'\n", fname);
        return false;
    }
    ObjDict* dict = new_dict();
    dict_set(dict, copy_string("\x1ftyped", 6), OBJ_VAL(copy_string(elem, (int)strlen(elem))));
    dict_set(dict, copy_string(inner_key, (int)strlen(inner_key)), OBJ_VAL(inner));
    *result = OBJ_VAL(dict);
    return true;
}

static bool jts_typed_inner_list(Value cont, const char* elem, ObjList** out) {
    (void)elem;
    Value inner;
    if (!dict_get(AS_DICT(cont), copy_string("\x1fitems", 6), &inner) || !IS_LIST(inner)) return false;
    *out = AS_LIST(inner);
    return true;
}

static bool native_typed_list(int arg_count, Value* args, Value* result) {
    return jts_typed_make(arg_count, args, result, "typed_list", "\x1fitems", (Obj*)new_list());
}

static bool native_typed_append(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: typed_append() expects 2 arguments\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_append", &elem)) return false;
    if (!jts_typed_elem_ok(elem, args[1])) return jts_typed_mismatch("typed_append", elem, args[1]);
    ObjList* items;
    if (!jts_typed_inner_list(args[0], elem, &items)) {
        native_set_last_error("typed_append(): expected a typed_list");
        fprintf(stderr, "JTS GO: typed_append(): expected a typed_list\n");
        return false;
    }
    list_append(items, args[1]);
    *result = args[0];
    return true;
}

static bool jts_typed_index(const char* fname, Value v, int* out) {
    if (!IS_NUMERIC(v)) {
        native_set_last_error("%s(): index must be a number", fname);
        fprintf(stderr, "JTS GO: %s(): index must be a number\n", fname);
        return false;
    }
    *out = (int)AS_NUMERIC(v);
    return true;
}

static bool native_typed_get(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: typed_get() expects 2 arguments\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_get", &elem)) return false;
    ObjList* items;
    if (!jts_typed_inner_list(args[0], elem, &items)) {
        native_set_last_error("typed_get(): expected a typed_list");
        fprintf(stderr, "JTS GO: typed_get(): expected a typed_list\n");
        return false;
    }
    int idx;
    if (!jts_typed_index("typed_get", args[1], &idx)) return false;
    if (idx < 0) idx += items->count;
    if (idx < 0 || idx >= items->count) {
        native_set_last_error("typed_get(): index out of bounds");
        fprintf(stderr, "JTS GO: typed_get(): index out of bounds\n");
        return false;
    }
    *result = items->values[idx];
    return true;
}

static bool native_typed_len(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: typed_len() expects 1 argument\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_len", &elem)) return false;
    ObjList* items;
    if (!jts_typed_inner_list(args[0], elem, &items)) {
        native_set_last_error("typed_len(): expected a typed_list");
        fprintf(stderr, "JTS GO: typed_len(): expected a typed_list\n");
        return false;
    }
    *result = NUMBER_VAL(items->count);
    return true;
}

static bool native_typed_list_set(int arg_count, Value* args, Value* result) {
    if (arg_count != 3) { fprintf(stderr, "JTS GO: typed_list_set() expects 3 arguments\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_list_set", &elem)) return false;
    ObjList* items;
    if (!jts_typed_inner_list(args[0], elem, &items)) {
        native_set_last_error("typed_list_set(): expected a typed_list");
        fprintf(stderr, "JTS GO: typed_list_set(): expected a typed_list\n");
        return false;
    }
    if (!jts_typed_elem_ok(elem, args[2])) return jts_typed_mismatch("typed_list_set", elem, args[2]);
    int idx;
    if (!jts_typed_index("typed_list_set", args[1], &idx)) return false;
    if (idx < 0) idx += items->count;
    if (idx < 0 || idx >= items->count) {
        native_set_last_error("typed_list_set(): index out of bounds");
        fprintf(stderr, "JTS GO: typed_list_set(): index out of bounds\n");
        return false;
    }
    items->values[idx] = args[2];
    *result = args[0];
    return true;
}

static bool native_typed_dict(int arg_count, Value* args, Value* result) {
    return jts_typed_make(arg_count, args, result, "typed_dict", "\x1fmap", (Obj*)new_dict());
}

static bool native_typed_dict_set(int arg_count, Value* args, Value* result) {
    if (arg_count != 3 || !IS_STRING(args[1])) { fprintf(stderr, "JTS GO: typed_dict_set() expects (dict, string key, value)\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_dict_set", &elem)) return false;
    if (!jts_typed_elem_ok(elem, args[2])) return jts_typed_mismatch("typed_dict_set", elem, args[2]);
    Value inner;
    if (!dict_get(AS_DICT(args[0]), copy_string("\x1fmap", 4), &inner) || !IS_DICT(inner)) {
        native_set_last_error("typed_dict_set(): expected a typed_dict");
        fprintf(stderr, "JTS GO: typed_dict_set(): expected a typed_dict\n");
        return false;
    }
    dict_set(AS_DICT(inner), AS_STRING(args[1]), args[2]);
    *result = args[0];
    return true;
}

static bool native_typed_dict_get(int arg_count, Value* args, Value* result) {
    if (arg_count != 2 || !IS_STRING(args[1])) { fprintf(stderr, "JTS GO: typed_dict_get() expects (dict, string key)\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_dict_get", &elem)) return false;
    Value inner;
    if (!dict_get(AS_DICT(args[0]), copy_string("\x1fmap", 4), &inner) || !IS_DICT(inner)) {
        native_set_last_error("typed_dict_get(): expected a typed_dict");
        fprintf(stderr, "JTS GO: typed_dict_get(): expected a typed_dict\n");
        return false;
    }
    Value found;
    if (!dict_get(AS_DICT(inner), AS_STRING(args[1]), &found)) {
        *result = VOID_VAL;
        return true;
    }
    *result = found;
    return true;
}

static bool native_typed_set(int arg_count, Value* args, Value* result) {
    return jts_typed_make(arg_count, args, result, "typed_set", "\x1fset", (Obj*)new_set());
}

static bool native_typed_set_add(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: typed_set_add() expects 2 arguments\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_set_add", &elem)) return false;
    if (!jts_typed_elem_ok(elem, args[1])) return jts_typed_mismatch("typed_set_add", elem, args[1]);
    Value inner;
    if (!dict_get(AS_DICT(args[0]), copy_string("\x1fset", 4), &inner) || !IS_SET(inner)) {
        native_set_last_error("typed_set_add(): expected a typed_set");
        fprintf(stderr, "JTS GO: typed_set_add(): expected a typed_set\n");
        return false;
    }
    set_add(AS_SET(inner), args[1]);
    *result = args[0];
    return true;
}

static bool native_typed_set_contains(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: typed_set_contains() expects 2 arguments\n"); return false; }
    const char* elem;
    if (!jts_typed_container(args[0], "typed_set_contains", &elem)) return false;
    Value inner;
    if (!dict_get(AS_DICT(args[0]), copy_string("\x1fset", 4), &inner) || !IS_SET(inner)) {
        native_set_last_error("typed_set_contains(): expected a typed_set");
        fprintf(stderr, "JTS GO: typed_set_contains(): expected a typed_set\n");
        return false;
    }
    *result = BOOL_VAL(jts_typed_elem_ok(elem, args[1]) && set_contains(AS_SET(inner), args[1]));
    return true;
}

/* ---- Regex engine (subset, no external dependencies) ----
   Syntax: literals, '.', classes [a-z] [^...], escapes \d\w\s\D\W\S\b\B,
   groups (...) capturing, (?:...) non-capturing, alternation |,
   quantifiers * + ? {n} {n,} {n,m} (greedy), anchors ^ $. Optional
   trailing flags argument: "i" for case-insensitive matching. */
typedef struct { int32_t lo, hi; } RxRange;
typedef struct {
    RxRange* ranges;
    int range_count, range_capacity;
    bool negated;
    bool has_digit, has_nondigit, has_word, has_nword, has_space, has_nspace;
} RxClass;

typedef enum { RXN_CHAR, RXN_ANY, RXN_CLASS, RXN_CONCAT, RXN_ALT, RXN_GROUP, RXN_REPEAT, RXN_ASTART, RXN_AEND, RXN_WB, RXN_NWB } RxNodeType;
typedef struct RxNode {
    RxNodeType type;
    int32_t ch;
    RxClass cls;
    struct RxNode** children;
    int child_count, child_capacity;
    struct RxNode* child;
    int min_rep, max_rep;
    int group_idx;
} RxNode;

typedef struct {
    const int32_t* pat;
    int patlen;
    int pos;
    int ngroups;
    bool case_i;
    char err[160];
} RxParser;

static RxNode* rx_new_node(RxNodeType type) {
    RxNode* node = (RxNode*)calloc(1, sizeof(RxNode));
    if (node) node->type = type;
    return node;
}

static void rx_add_child(RxNode* parent, RxNode* child) {
    if (parent->child_count == parent->child_capacity) {
        parent->child_capacity = parent->child_capacity < 4 ? 4 : parent->child_capacity * 2;
        parent->children = (RxNode**)realloc(parent->children, sizeof(RxNode*) * (size_t)parent->child_capacity);
    }
    parent->children[parent->child_count++] = child;
}

static void rx_class_add_range(RxClass* cls, int32_t lo, int32_t hi) {
    if (cls->range_count == cls->range_capacity) {
        cls->range_capacity = cls->range_capacity < 8 ? 8 : cls->range_capacity * 2;
        cls->ranges = (RxRange*)realloc(cls->ranges, sizeof(RxRange) * (size_t)cls->range_capacity);
    }
    cls->ranges[cls->range_count].lo = lo;
    cls->ranges[cls->range_count].hi = hi;
    cls->range_count++;
}

static void rx_free_tree(RxNode* node) {
    if (node == NULL) return;
    for (int i = 0; i < node->child_count; i++) rx_free_tree(node->children[i]);
    free(node->children);
    rx_free_tree(node->child);
    free(node->cls.ranges);
    free(node);
}

static RxNode* rx_parse_alt(RxParser* parser);

static bool rx_is_word_cp(int32_t cp) {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= '0' && cp <= '9') || cp == '_' || cp >= 128;
}
static bool rx_is_digit_cp(int32_t cp) { return cp >= '0' && cp <= '9'; }
static bool rx_is_space_cp(int32_t cp) { return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == '\v'; }

/* Reads one class char; returns 1 + cp, 2 + flagkind (1 digit 2 word 3 space, negated variants 4/5/6), 0 on error/end. */
static int rx_class_char(RxParser* parser, int32_t* out_cp, int* out_flag) {
    if (parser->pos >= parser->patlen) return 0;
    int32_t c = parser->pat[parser->pos++];
    if (c != '\\') { *out_cp = c; return 1; }
    if (parser->pos >= parser->patlen) return 0;
    int32_t e = parser->pat[parser->pos++];
    switch (e) {
        case 'd': *out_flag = 1; return 2;
        case 'w': *out_flag = 2; return 2;
        case 's': *out_flag = 3; return 2;
        case 'D': *out_flag = 4; return 2;
        case 'W': *out_flag = 5; return 2;
        case 'S': *out_flag = 6; return 2;
        case 'n': *out_cp = '\n'; return 1;
        case 't': *out_cp = '\t'; return 1;
        case 'r': *out_cp = '\r'; return 1;
        default: *out_cp = e; return 1;
    }
}

static RxNode* rx_parse_class(RxParser* parser) {
    /* '[' already consumed */
    RxNode* node = rx_new_node(RXN_CLASS);
    if (node->cls.negated) {}
    if (parser->pos < parser->patlen && parser->pat[parser->pos] == '^') {
        node->cls.negated = true;
        parser->pos++;
    }
    bool first = true;
    if (parser->pos < parser->patlen && parser->pat[parser->pos] == ']') {
        rx_class_add_range(&node->cls, ']', ']');
        parser->pos++;
        first = false;
    }
    while (parser->pos < parser->patlen) {
        if (parser->pat[parser->pos] == ']' && !first) {
            parser->pos++;
            return node;
        }
        first = false;
        int32_t lo;
        int flag;
        int kind = rx_class_char(parser, &lo, &flag);
        if (kind == 0) break;
        if (kind == 2) {
            if (flag == 1) node->cls.has_digit = true;
            else if (flag == 2) node->cls.has_word = true;
            else if (flag == 3) node->cls.has_space = true;
            else if (flag == 4) node->cls.has_nondigit = true;
            else if (flag == 5) node->cls.has_nword = true;
            else if (flag == 6) node->cls.has_nspace = true;
            continue;
        }
        if (parser->pos < parser->patlen && parser->pat[parser->pos] == '-' &&
            parser->pos + 1 < parser->patlen && parser->pat[parser->pos + 1] != ']') {
            parser->pos++; /* '-' */
            int32_t hi;
            int hflag;
            int hkind = rx_class_char(parser, &hi, &hflag);
            if (hkind == 0) break;
            if (hkind == 2) {
                snprintf(parser->err, sizeof(parser->err), "invalid character range");
                rx_free_tree(node);
                return NULL;
            }
            if (hi < lo) {
                snprintf(parser->err, sizeof(parser->err), "invalid character range (start > end)");
                rx_free_tree(node);
                return NULL;
            }
            rx_class_add_range(&node->cls, lo, hi);
        } else {
            rx_class_add_range(&node->cls, lo, lo);
        }
    }
    snprintf(parser->err, sizeof(parser->err), "unterminated character class");
    rx_free_tree(node);
    return NULL;
}

static RxNode* rx_parse_atom(RxParser* parser) {
    if (parser->pos >= parser->patlen) return NULL;
    int32_t c = parser->pat[parser->pos];
    if (c == '(') {
        parser->pos++;
        bool capture = true;
        if (parser->pos + 1 < parser->patlen && parser->pat[parser->pos] == '?' && parser->pat[parser->pos + 1] == ':') {
            capture = false;
            parser->pos += 2;
        }
        int group_idx = 0;
        if (capture) {
            if (++parser->ngroups > 16) {
                snprintf(parser->err, sizeof(parser->err), "too many capture groups (max 16)");
                return NULL;
            }
            group_idx = parser->ngroups;
        }
        RxNode* inner = rx_parse_alt(parser);
        if (inner == NULL) return NULL;
        if (parser->pos >= parser->patlen || parser->pat[parser->pos] != ')') {
            snprintf(parser->err, sizeof(parser->err), "unclosed group");
            rx_free_tree(inner);
            return NULL;
        }
        parser->pos++;
        RxNode* node = rx_new_node(RXN_GROUP);
        node->child = inner;
        node->group_idx = group_idx;
        return node;
    }
    if (c == '[') {
        parser->pos++;
        return rx_parse_class(parser);
    }
    if (c == '.') { parser->pos++; return rx_new_node(RXN_ANY); }
    if (c == '^') { parser->pos++; return rx_new_node(RXN_ASTART); }
    if (c == '$') { parser->pos++; return rx_new_node(RXN_AEND); }
    if (c == '\\') {
        parser->pos++;
        if (parser->pos >= parser->patlen) {
            snprintf(parser->err, sizeof(parser->err), "trailing backslash");
            return NULL;
        }
        int32_t e = parser->pat[parser->pos++];
        RxNode* node;
        switch (e) {
            case 'd': case 'w': case 's': case 'D': case 'W': case 'S': {
                node = rx_new_node(RXN_CLASS);
                if (e == 'd') node->cls.has_digit = true;
                else if (e == 'w') node->cls.has_word = true;
                else if (e == 's') node->cls.has_space = true;
                else if (e == 'D') node->cls.has_nondigit = true;
                else if (e == 'W') node->cls.has_nword = true;
                else node->cls.has_nspace = true;
                return node;
            }
            case 'b': return rx_new_node(RXN_WB);
            case 'B': return rx_new_node(RXN_NWB);
            case 'n': e = '\n'; break;
            case 't': e = '\t'; break;
            case 'r': e = '\r'; break;
            case 'f': e = '\f'; break;
            case 'v': e = '\v'; break;
            default: break;
        }
        node = rx_new_node(RXN_CHAR);
        node->ch = e;
        return node;
    }
    parser->pos++;
    RxNode* node = rx_new_node(RXN_CHAR);
    node->ch = c;
    return node;
}

static bool rx_try_parse_brace_quantifier(RxParser* parser, int* min_out, int* max_out, int* consumed) {
    /* At '{'. Recognize {n} {n,} {n,m} with values <= 1000; else not a quantifier. */
    int i = parser->pos + 1;
    long n = 0;
    bool any_digit = false;
    while (i < parser->patlen && parser->pat[i] >= '0' && parser->pat[i] <= '9') {
        n = n * 10 + (parser->pat[i] - '0');
        if (n > 1000) return false;
        any_digit = true;
        i++;
    }
    if (!any_digit) return false;
    if (i < parser->patlen && parser->pat[i] == '}') {
        *min_out = (int)n; *max_out = (int)n; *consumed = (i + 1) - parser->pos;
        return true;
    }
    if (i < parser->patlen && parser->pat[i] == ',') {
        i++;
        bool any2 = false;
        long m = 0;
        while (i < parser->patlen && parser->pat[i] >= '0' && parser->pat[i] <= '9') {
            m = m * 10 + (parser->pat[i] - '0');
            if (m > 1000) return false;
            any2 = true;
            i++;
        }
        if (i < parser->patlen && parser->pat[i] == '}') {
            *min_out = (int)n;
            *max_out = any2 ? (int)m : -1;
            if (any2 && m < n) {
                snprintf(parser->err, sizeof(parser->err), "invalid quantifier range {%ld,%ld}", n, m);
                return false;
            }
            *consumed = (i + 1) - parser->pos;
            return true;
        }
    }
    return false;
}

static RxNode* rx_parse_repeat(RxParser* parser) {
    RxNode* atom = rx_parse_atom(parser);
    if (atom == NULL) return NULL;
    for (;;) {
        if (parser->pos >= parser->patlen) break;
        int32_t c = parser->pat[parser->pos];
        int min_rep, max_rep;
        if (c == '*') { min_rep = 0; max_rep = -1; parser->pos++; }
        else if (c == '+') { min_rep = 1; max_rep = -1; parser->pos++; }
        else if (c == '?') { min_rep = 0; max_rep = 1; parser->pos++; }
        else if (c == '{') {
            int consumed;
            if (!rx_try_parse_brace_quantifier(parser, &min_rep, &max_rep, &consumed)) {
                if (parser->err[0] != '\0') { rx_free_tree(atom); return NULL; }
                break;
            }
            parser->pos += consumed;
        } else break;
        RxNode* rep = rx_new_node(RXN_REPEAT);
        rep->child = atom;
        rep->min_rep = min_rep;
        rep->max_rep = max_rep;
        atom = rep;
    }
    return atom;
}

static RxNode* rx_parse_concat(RxParser* parser) {
    RxNode* node = rx_new_node(RXN_CONCAT);
    while (parser->pos < parser->patlen) {
        int32_t c = parser->pat[parser->pos];
        if (c == '|' || c == ')') break;
        RxNode* child = rx_parse_repeat(parser);
        if (child == NULL) { rx_free_tree(node); return NULL; }
        rx_add_child(node, child);
    }
    return node;
}

static RxNode* rx_parse_alt(RxParser* parser) {
    RxNode* first = rx_parse_concat(parser);
    if (first == NULL) return NULL;
    if (parser->pos >= parser->patlen || parser->pat[parser->pos] != '|') return first;
    RxNode* node = rx_new_node(RXN_ALT);
    rx_add_child(node, first);
    while (parser->pos < parser->patlen && parser->pat[parser->pos] == '|') {
        parser->pos++;
        RxNode* alt = rx_parse_concat(parser);
        if (alt == NULL) { rx_free_tree(node); return NULL; }
        rx_add_child(node, alt);
    }
    return node;
}

typedef enum { RXI_CHAR, RXI_ANY, RXI_CLASS, RXI_SPLIT, RXI_JMP, RXI_SAVE, RXI_ASTART, RXI_AEND, RXI_WB, RXI_NWB, RXI_MATCH } RxInstType;
typedef struct {
    RxInstType type;
    int32_t ch;
    RxClass cls;
    int x, y;
    int slot;
} RxInst;

typedef struct {
    RxInst* code;
    int count, capacity;
    int ngroups;
    bool case_i;
    char err[160];
} RxProg;

static int rx_emit(RxProg* prog, RxInst inst) {
    if (prog->count == prog->capacity) {
        prog->capacity = prog->capacity < 16 ? 16 : prog->capacity * 2;
        prog->code = (RxInst*)realloc(prog->code, sizeof(RxInst) * (size_t)prog->capacity);
    }
    prog->code[prog->count] = inst;
    return prog->count++;
}

static bool rx_compile_node(RxProg* prog, RxNode* node) {
    RxInst inst;
    switch (node->type) {
        case RXN_CHAR:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_CHAR; inst.ch = node->ch;
            rx_emit(prog, inst);
            return true;
        case RXN_ANY:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_ANY;
            rx_emit(prog, inst);
            return true;
        case RXN_CLASS: {
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_CLASS;
            inst.cls = node->cls;
            if (node->cls.range_count > 0) {
                inst.cls.ranges = (RxRange*)malloc(sizeof(RxRange) * (size_t)node->cls.range_count);
                memcpy(inst.cls.ranges, node->cls.ranges, sizeof(RxRange) * (size_t)node->cls.range_count);
            }
            rx_emit(prog, inst);
            return true;
        }
        case RXN_ASTART:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_ASTART; rx_emit(prog, inst); return true;
        case RXN_AEND:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_AEND; rx_emit(prog, inst); return true;
        case RXN_WB:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_WB; rx_emit(prog, inst); return true;
        case RXN_NWB:
            memset(&inst, 0, sizeof(inst)); inst.type = RXI_NWB; rx_emit(prog, inst); return true;
        case RXN_GROUP:
            if (node->group_idx > 0) {
                memset(&inst, 0, sizeof(inst)); inst.type = RXI_SAVE; inst.slot = node->group_idx * 2;
                rx_emit(prog, inst);
            }
            if (!rx_compile_node(prog, node->child)) return false;
            if (node->group_idx > 0) {
                memset(&inst, 0, sizeof(inst)); inst.type = RXI_SAVE; inst.slot = node->group_idx * 2 + 1;
                rx_emit(prog, inst);
            }
            return true;
        case RXN_CONCAT:
            for (int i = 0; i < node->child_count; i++) {
                if (!rx_compile_node(prog, node->children[i])) return false;
            }
            return true;
        case RXN_ALT: {
            int jmp_count = 0;
            int jmp_cap = 0;
            int* jmps = NULL;
            for (int i = 0; i < node->child_count; i++) {
                if (i < node->child_count - 1) {
                    memset(&inst, 0, sizeof(inst)); inst.type = RXI_SPLIT; inst.x = prog->count + 1; inst.y = -1;
                    int split_idx = rx_emit(prog, inst);
                    if (!rx_compile_node(prog, node->children[i])) { free(jmps); return false; }
                    memset(&inst, 0, sizeof(inst)); inst.type = RXI_JMP; inst.x = -1;
                    int jmp_idx = rx_emit(prog, inst);
                    if (jmp_count == jmp_cap) { jmp_cap = jmp_cap < 4 ? 4 : jmp_cap * 2; jmps = (int*)realloc(jmps, sizeof(int) * (size_t)jmp_cap); }
                    jmps[jmp_count++] = jmp_idx;
                    prog->code[split_idx].y = prog->count;
                } else {
                    if (!rx_compile_node(prog, node->children[i])) { free(jmps); return false; }
                }
            }
            for (int i = 0; i < jmp_count; i++) prog->code[jmps[i]].x = prog->count;
            free(jmps);
            return true;
        }
        case RXN_REPEAT: {
            if (node->max_rep == 0) return true;
            for (int i = 0; i < node->min_rep; i++) {
                if (!rx_compile_node(prog, node->child)) return false;
            }
            if (node->max_rep < 0) {
                int loop_start = prog->count;
                memset(&inst, 0, sizeof(inst)); inst.type = RXI_SPLIT; inst.x = loop_start + 1; inst.y = -1;
                int split_idx = rx_emit(prog, inst);
                if (!rx_compile_node(prog, node->child)) return false;
                memset(&inst, 0, sizeof(inst)); inst.type = RXI_JMP; inst.x = loop_start;
                rx_emit(prog, inst);
                prog->code[split_idx].y = prog->count;
                return true;
            }
            int extra = node->max_rep - node->min_rep;
            int* splits = NULL;
            int split_count = 0, split_cap = 0;
            for (int i = 0; i < extra; i++) {
                memset(&inst, 0, sizeof(inst)); inst.type = RXI_SPLIT; inst.x = prog->count + 1; inst.y = -1;
                int split_idx = rx_emit(prog, inst);
                if (split_count == split_cap) { split_cap = split_cap < 4 ? 4 : split_cap * 2; splits = (int*)realloc(splits, sizeof(int) * (size_t)split_cap); }
                splits[split_count++] = split_idx;
                if (!rx_compile_node(prog, node->child)) { free(splits); return false; }
            }
            for (int i = 0; i < split_count; i++) prog->code[splits[i]].y = prog->count;
            free(splits);
            return true;
        }
    }
    return false;
}

static void rx_free_prog(RxProg* prog) {
    for (int i = 0; i < prog->count; i++) {
        if (prog->code[i].type == RXI_CLASS) free(prog->code[i].cls.ranges);
    }
    free(prog->code);
    prog->code = NULL;
    prog->count = prog->capacity = 0;
}

static int32_t* jts_decode_utf8_cps(const char* s, int len, int* out_len) {
    int32_t* cps = (int32_t*)malloc(sizeof(int32_t) * (size_t)(len + 1));
    int count = 0;
    for (int i = 0; i < len; ) {
        int clen;
        int cp = jts_utf8_decode(s, len, i, &clen);
        if (clen <= 0) clen = 1;
        if (cp < 0) cp = (unsigned char)s[i];
        cps[count++] = cp;
        i += clen;
    }
    *out_len = count;
    return cps;
}

static bool jts_regex_compile(const char* pattern, int pat_len, bool case_i, RxProg* prog) {
    memset(prog, 0, sizeof(*prog));
    prog->case_i = case_i;
    int pat_cps_len = 0;
    int32_t* pat_cps = jts_decode_utf8_cps(pattern, pat_len, &pat_cps_len);
    RxParser parser;
    memset(&parser, 0, sizeof(parser));
    parser.pat = pat_cps;
    parser.patlen = pat_cps_len;
    parser.case_i = case_i;
    RxNode* root = rx_parse_alt(&parser);
    if (root == NULL) {
        snprintf(prog->err, sizeof(prog->err), "%s", parser.err[0] ? parser.err : "invalid pattern");
        free(pat_cps);
        return false;
    }
    if (parser.pos < parser.patlen) {
        snprintf(prog->err, sizeof(prog->err), "unmatched ')'");
        rx_free_tree(root);
        free(pat_cps);
        return false;
    }
    prog->ngroups = parser.ngroups;
    RxInst inst;
    memset(&inst, 0, sizeof(inst)); inst.type = RXI_SAVE; inst.slot = 0; rx_emit(prog, inst);
    bool ok = rx_compile_node(prog, root);
    memset(&inst, 0, sizeof(inst)); inst.type = RXI_SAVE; inst.slot = 1; rx_emit(prog, inst);
    memset(&inst, 0, sizeof(inst)); inst.type = RXI_MATCH; rx_emit(prog, inst);
    rx_free_tree(root);
    free(pat_cps);
    if (!ok) {
        snprintf(prog->err, sizeof(prog->err), "failed to compile pattern");
        rx_free_prog(prog);
        return false;
    }
    return true;
}

typedef struct {
    RxProg* prog;
    const int32_t* text;
    int textlen;
    bool full;
    long steps;
    bool overflow;
    int match_end;
} RxVM;

static bool rx_char_eq(int32_t a, int32_t b, bool case_i) {
    if (case_i) return cp_to_lower(a) == cp_to_lower(b);
    return a == b;
}

static bool rx_class_match(RxClass* cls, int32_t cp, bool case_i) {
    bool matched = false;
    for (int variant = 0; variant < 2 && !matched; variant++) {
        int32_t v = cp;
        if (variant == 1) {
            if (!case_i) break;
            v = cp_to_lower(cp);
            if (v == cp) { v = cp_to_upper(cp); if (v == cp) break; }
        }
        for (int i = 0; i < cls->range_count; i++) {
            if (v >= cls->ranges[i].lo && v <= cls->ranges[i].hi) { matched = true; break; }
        }
        if (!matched) {
            if (cls->has_digit && rx_is_digit_cp(v)) matched = true;
            else if (cls->has_nondigit && !rx_is_digit_cp(v)) matched = true;
            else if (cls->has_word && rx_is_word_cp(v)) matched = true;
            else if (cls->has_nword && !rx_is_word_cp(v)) matched = true;
            else if (cls->has_space && rx_is_space_cp(v)) matched = true;
            else if (cls->has_nspace && !rx_is_space_cp(v)) matched = true;
        }
    }
    return cls->negated ? !matched : matched;
}

static bool rx_vm_run(RxVM* vm, int pc, int pos, int* caps) {
    for (;;) {
        if (++vm->steps > 4000000) { vm->overflow = true; return false; }
        RxInst* inst = &vm->prog->code[pc];
        switch (inst->type) {
            case RXI_CHAR:
                if (pos < vm->textlen && rx_char_eq(inst->ch, vm->text[pos], vm->prog->case_i)) { pos++; pc++; continue; }
                return false;
            case RXI_ANY:
                if (pos < vm->textlen && vm->text[pos] != '\n') { pos++; pc++; continue; }
                return false;
            case RXI_CLASS:
                if (pos < vm->textlen && rx_class_match(&inst->cls, vm->text[pos], vm->prog->case_i)) { pos++; pc++; continue; }
                return false;
            case RXI_SAVE: {
                int old = caps[inst->slot];
                caps[inst->slot] = pos;
                if (rx_vm_run(vm, pc + 1, pos, caps)) return true;
                caps[inst->slot] = old;
                return false;
            }
            case RXI_SPLIT: {
                int saved[34];
                int nslots = 2 * (vm->prog->ngroups + 1);
                memcpy(saved, caps, sizeof(int) * (size_t)nslots);
                if (rx_vm_run(vm, inst->x, pos, caps)) return true;
                memcpy(caps, saved, sizeof(int) * (size_t)nslots);
                return rx_vm_run(vm, inst->y, pos, caps);
            }
            case RXI_JMP:
                pc = inst->x;
                continue;
            case RXI_ASTART:
                if (pos == 0) { pc++; continue; }
                return false;
            case RXI_AEND:
                if (pos == vm->textlen) { pc++; continue; }
                return false;
            case RXI_WB: {
                bool lw = pos > 0 && rx_is_word_cp(vm->text[pos - 1]);
                bool rw = pos < vm->textlen && rx_is_word_cp(vm->text[pos]);
                if (lw != rw) { pc++; continue; }
                return false;
            }
            case RXI_NWB: {
                bool lw = pos > 0 && rx_is_word_cp(vm->text[pos - 1]);
                bool rw = pos < vm->textlen && rx_is_word_cp(vm->text[pos]);
                if (lw == rw) { pc++; continue; }
                return false;
            }
            case RXI_MATCH:
                if (vm->full && pos != vm->textlen) return false;
                vm->match_end = pos;
                return true;
        }
    }
}

static bool jts_regex_search(RxProg* prog, const int32_t* text, int textlen, int start_pos,
                             bool full, int* caps, int* match_start, int* match_end, bool* overflow_out) {
    RxVM vm;
    memset(&vm, 0, sizeof(vm));
    vm.prog = prog;
    vm.text = text;
    vm.textlen = textlen;
    vm.full = full;
    int nslots = 2 * (prog->ngroups + 1);
    int limit = full ? 0 : textlen;
    for (int start = start_pos; start <= limit; start++) {
        for (int i = 0; i < nslots; i++) caps[i] = -1;
        vm.steps = 0;
        vm.overflow = false;
        vm.match_end = -1;
        if (rx_vm_run(&vm, 0, start, caps)) {
            *match_start = caps[0];
            *match_end = caps[1];
            *overflow_out = false;
            return true;
        }
        if (vm.overflow) {
            *overflow_out = true;
            return false;
        }
    }
    *overflow_out = false;
    return false;
}

static bool jts_regex_parse_flags(Value flag_arg, bool* case_i_out, const char* fname) {
    *case_i_out = false;
    if (IS_VOID(flag_arg)) return true;
    if (!IS_STRING(flag_arg)) {
        native_set_last_error("%s(): flags must be a string", fname);
        fprintf(stderr, "JTS GO: %s(): flags must be a string\n", fname);
        return false;
    }
    const char* flags = AS_CSTRING(flag_arg);
    for (int i = 0; flags[i] != '\0'; i++) {
        if (flags[i] == 'i') *case_i_out = true;
        else {
            native_set_last_error("%s(): unknown flag '%c'", fname, flags[i]);
            fprintf(stderr, "JTS GO: %s(): unknown flag '%c'\n", fname, flags[i]);
            return false;
        }
    }
    return true;
}

static bool jts_regex_begin(const char* fname, Value pattern_val, Value text_val, Value flags_val,
                            RxProg* prog, int32_t** text_cps_out, int* text_len_out,
                            const char** text_chars_out, int* text_bytes_out) {
    *text_cps_out = NULL;
    if (!IS_STRING(pattern_val) || !IS_STRING(text_val)) {
        native_set_last_error("%s(): text and pattern must be strings", fname);
        fprintf(stderr, "JTS GO: %s(): text and pattern must be strings\n", fname);
        return false;
    }
    bool case_i = false;
    if (!jts_regex_parse_flags(flags_val, &case_i, fname)) return false;
    ObjString* pat_str = AS_STRING(pattern_val);
    if (!jts_regex_compile(pat_str->chars, pat_str->length, case_i, prog)) {
        native_set_last_error("%s(): invalid regex: %s", fname, prog->err);
        fprintf(stderr, "JTS GO: %s(): invalid regex: %s\n", fname, prog->err);
        return false;
    }
    ObjString* text_str = AS_STRING(text_val);
    *text_chars_out = text_str->chars;
    *text_bytes_out = text_str->length;
    *text_cps_out = jts_decode_utf8_cps(text_str->chars, text_str->length, text_len_out);
    return true;
}

static void jts_regex_cleanup(RxProg* prog, int32_t* text_cps) {
    rx_free_prog(prog);
    free(text_cps);
}

static Value jts_regex_slice_string(const char* chars, int byte_len, int cp_start, int cp_end) {
    int bs = jts_utf8_offset(chars, byte_len, cp_start);
    int be = jts_utf8_offset(chars, byte_len, cp_end);
    if (bs < 0) bs = 0;
    if (be < 0) be = byte_len;
    return OBJ_VAL(copy_string(chars + bs, be - bs));
}

static bool jts_regex_step_error(const char* fname) {
    native_set_last_error("%s(): regex step limit exceeded", fname);
    fprintf(stderr, "JTS GO: %s(): regex step limit exceeded\n", fname);
    return false;
}

static bool native_regex_search(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3) { fprintf(stderr, "JTS GO: regex_search() expects (text, pattern[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 3 ? args[2] : VOID_VAL;
    if (!jts_regex_begin("regex_search", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    int caps[34]; int ms, me; bool overflow;
    bool found = jts_regex_search(&prog, text_cps, text_len, 0, false, caps, &ms, &me, &overflow);
    jts_regex_cleanup(&prog, text_cps);
    if (overflow) return jts_regex_step_error("regex_search");
    *result = BOOL_VAL(found);
    return true;
}

static bool native_regex_match(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3) { fprintf(stderr, "JTS GO: regex_match() expects (text, pattern[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 3 ? args[2] : VOID_VAL;
    if (!jts_regex_begin("regex_match", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    int caps[34]; int ms, me; bool overflow;
    bool found = jts_regex_search(&prog, text_cps, text_len, 0, true, caps, &ms, &me, &overflow);
    jts_regex_cleanup(&prog, text_cps);
    if (overflow) return jts_regex_step_error("regex_match");
    *result = BOOL_VAL(found);
    return true;
}

static bool native_regex_find(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3) { fprintf(stderr, "JTS GO: regex_find() expects (text, pattern[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 3 ? args[2] : VOID_VAL;
    if (!jts_regex_begin("regex_find", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    int caps[34]; int ms, me; bool overflow;
    bool found = jts_regex_search(&prog, text_cps, text_len, 0, false, caps, &ms, &me, &overflow);
    if (overflow) { jts_regex_cleanup(&prog, text_cps); return jts_regex_step_error("regex_find"); }
    *result = found ? jts_regex_slice_string(text_chars, text_bytes, ms, me) : VOID_VAL;
    jts_regex_cleanup(&prog, text_cps);
    return true;
}

static bool native_regex_find_all(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3) { fprintf(stderr, "JTS GO: regex_find_all() expects (text, pattern[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 3 ? args[2] : VOID_VAL;
    if (!jts_regex_begin("regex_find_all", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    ObjList* list = new_list();
    int pos = 0;
    while (pos <= text_len) {
        int caps[34]; int ms, me; bool overflow;
        bool found = jts_regex_search(&prog, text_cps, text_len, pos, false, caps, &ms, &me, &overflow);
        if (overflow) { jts_regex_cleanup(&prog, text_cps); return jts_regex_step_error("regex_find_all"); }
        if (!found) break;
        list_append(list, jts_regex_slice_string(text_chars, text_bytes, ms, me));
        pos = me > ms ? me : me + 1;
        if (me == ms && ms >= text_len) break;
    }
    jts_regex_cleanup(&prog, text_cps);
    *result = OBJ_VAL(list);
    return true;
}

static bool native_regex_replace(int arg_count, Value* args, Value* result) {
    if (arg_count < 3 || arg_count > 4 || !IS_STRING(args[2])) { fprintf(stderr, "JTS GO: regex_replace() expects (text, pattern, replacement[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 4 ? args[3] : VOID_VAL;
    if (!jts_regex_begin("regex_replace", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    ObjString* repl_str = AS_STRING(args[2]);
    size_t cap = (size_t)text_bytes + (size_t)repl_str->length + 16;
    char* out = (char*)malloc(cap);
    size_t out_len = 0;
    int pos = 0;
    int last_copied = 0;
    bool failed = false;
    while (pos <= text_len) {
        int caps[34]; int ms, me; bool overflow;
        bool found = jts_regex_search(&prog, text_cps, text_len, pos, false, caps, &ms, &me, &overflow);
        if (overflow) { failed = true; break; }
        if (!found) break;
        int seg_bs = jts_utf8_offset(text_chars, text_bytes, last_copied);
        int seg_be = jts_utf8_offset(text_chars, text_bytes, ms);
        if (seg_bs < 0) seg_bs = 0;
        if (seg_be < 0) seg_be = text_bytes;
        if (seg_be > seg_bs) {
            if (out_len + (size_t)(seg_be - seg_bs) + 1 > cap) { cap = (out_len + (size_t)(seg_be - seg_bs)) * 2 + 16; out = (char*)realloc(out, cap); }
            memcpy(out + out_len, text_chars + seg_bs, (size_t)(seg_be - seg_bs));
            out_len += (size_t)(seg_be - seg_bs);
        }
        for (int ri = 0; ri < repl_str->length; ri++) {
            char rc = repl_str->chars[ri];
            if (rc == '$' && ri + 1 < repl_str->length && repl_str->chars[ri + 1] >= '0' && repl_str->chars[ri + 1] <= '9') {
                int g = repl_str->chars[ri + 1] - '0';
                ri++;
                if (g == 0 || (g <= prog.ngroups && caps[g * 2] >= 0 && caps[g * 2 + 1] >= caps[g * 2])) {
                    int gs = g == 0 ? ms : caps[g * 2];
                    int ge = g == 0 ? me : caps[g * 2 + 1];
                    int gbs = jts_utf8_offset(text_chars, text_bytes, gs);
                    int gbe = jts_utf8_offset(text_chars, text_bytes, ge);
                    if (gbs >= 0 && gbe >= gbs) {
                        if (out_len + (size_t)(gbe - gbs) + 1 > cap) { cap = (out_len + (size_t)(gbe - gbs)) * 2 + 16; out = (char*)realloc(out, cap); }
                        memcpy(out + out_len, text_chars + gbs, (size_t)(gbe - gbs));
                        out_len += (size_t)(gbe - gbs);
                    }
                }
            } else {
                if (out_len + 2 > cap) { cap *= 2; out = (char*)realloc(out, cap); }
                out[out_len++] = rc;
            }
        }
        last_copied = me;
        pos = me > ms ? me : me + 1;
        if (me == ms && ms >= text_len) { last_copied = text_len; break; }
    }
    if (failed) {
        free(out);
        jts_regex_cleanup(&prog, text_cps);
        return jts_regex_step_error("regex_replace");
    }
    {
        int seg_bs = jts_utf8_offset(text_chars, text_bytes, last_copied);
        if (seg_bs < 0) seg_bs = 0;
        if (seg_bs < text_bytes) {
            if (out_len + (size_t)(text_bytes - seg_bs) + 1 > cap) { cap = out_len + (size_t)(text_bytes - seg_bs) + 16; out = (char*)realloc(out, cap); }
            memcpy(out + out_len, text_chars + seg_bs, (size_t)(text_bytes - seg_bs));
            out_len += (size_t)(text_bytes - seg_bs);
        }
    }
    jts_regex_cleanup(&prog, text_cps);
    if (out_len + 1 > cap) { cap = out_len + 1; out = (char*)realloc(out, cap); }
    out[out_len] = '\0';
    *result = OBJ_VAL(take_string(out, (int)out_len));
    return true;
}

static bool native_regex_split(int arg_count, Value* args, Value* result) {
    if (arg_count < 2 || arg_count > 3) { fprintf(stderr, "JTS GO: regex_split() expects (text, pattern[, flags])\n"); return false; }
    RxProg prog; int32_t* text_cps; int text_len; const char* text_chars; int text_bytes;
    Value flags = arg_count == 3 ? args[2] : VOID_VAL;
    if (!jts_regex_begin("regex_split", args[1], args[0], flags, &prog, &text_cps, &text_len, &text_chars, &text_bytes)) return false;
    ObjList* list = new_list();
    int pos = 0;
    int last = 0;
    while (pos <= text_len) {
        int caps[34]; int ms, me; bool overflow;
        bool found = jts_regex_search(&prog, text_cps, text_len, pos, false, caps, &ms, &me, &overflow);
        if (overflow) { jts_regex_cleanup(&prog, text_cps); return jts_regex_step_error("regex_split"); }
        if (!found) break;
        if (me == ms) {
            pos = me + 1;
            continue;
        }
        list_append(list, jts_regex_slice_string(text_chars, text_bytes, last, ms));
        last = me;
        pos = me;
    }
    list_append(list, jts_regex_slice_string(text_chars, text_bytes, last, text_len));
    jts_regex_cleanup(&prog, text_cps);
    *result = OBJ_VAL(list);
    return true;
}

/* ---- List algorithm helpers (higher-order functions) ---- */
static bool jts_is_truthy_value(Value v) {
    if (IS_VOID(v)) return false;
    if (IS_BOOL(v)) return AS_BOOL(v);
    if (IS_NUMBER(v)) return AS_NUMBER(v) != 0;
    if (IS_INT(v)) return AS_INT(v) != 0;
    if (IS_STRING(v)) return AS_STRING(v)->length > 0;
    if (IS_LIST(v)) return AS_LIST(v)->count > 0;
    if (IS_SET(v)) return AS_SET(v)->count > 0;
    if (IS_DICT(v)) return AS_DICT(v)->entries.live > 0;
    return true;
}

static int jts_compare_values(Value a, Value b) {
    if (IS_NUMERIC(a) && IS_NUMERIC(b)) {
        long double da = (long double)AS_NUMERIC(a);
        long double db = (long double)AS_NUMERIC(b);
        if (da < db) return -1;
        if (da > db) return 1;
        return 0;
    }
    if (IS_STRING(a) && IS_STRING(b)) {
        ObjString* sa = AS_STRING(a);
        ObjString* sb = AS_STRING(b);
        int minlen = sa->length < sb->length ? sa->length : sb->length;
        int cmp = memcmp(sa->chars, sb->chars, (size_t)minlen);
        if (cmp != 0) return cmp < 0 ? -1 : 1;
        if (sa->length < sb->length) return -1;
        if (sa->length > sb->length) return 1;
        return 0;
    }
    if (IS_BOOL(a) && IS_BOOL(b)) {
        int da = AS_BOOL(a) ? 1 : 0;
        int db = AS_BOOL(b) ? 1 : 0;
        return da < db ? -1 : (da > db ? 1 : 0);
    }
    return strcmp(jts_value_type_name(a), jts_value_type_name(b));
}

static bool jts_check_list_and_fn(Value list_val, Value fn_val, const char* fname, ObjList** list_out) {
    if (!IS_LIST(list_val)) {
        native_set_last_error("%s(): first argument must be a list", fname);
        fprintf(stderr, "JTS GO: %s(): first argument must be a list\n", fname);
        return false;
    }
    if (!IS_CLOSURE(fn_val) && !IS_FUNCTION(fn_val)) {
        native_set_last_error("%s(): expected a function argument", fname);
        fprintf(stderr, "JTS GO: %s(): expected a function argument\n", fname);
        return false;
    }
    *list_out = AS_LIST(list_val);
    return true;
}

static bool jts_call_predicate(Value fn, Value arg, bool* out) {
    Value res;
    if (!vm_invoke_with_args(fn, &arg, 1, &res)) return false;
    *out = jts_is_truthy_value(res);
    return true;
}

static bool native_map_list(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: map_list() expects (list, function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "map_list", &list)) return false;
    ObjList* out = new_list();
    for (int i = 0; i < list->count; i++) {
        Value mapped;
        if (!vm_invoke_with_args(args[1], &list->values[i], 1, &mapped)) return false;
        list_append(out, mapped);
    }
    *result = OBJ_VAL(out);
    return true;
}

static bool native_filter_list(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: filter_list() expects (list, function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "filter_list", &list)) return false;
    ObjList* out = new_list();
    for (int i = 0; i < list->count; i++) {
        bool keep;
        if (!jts_call_predicate(args[1], list->values[i], &keep)) return false;
        if (keep) list_append(out, list->values[i]);
    }
    *result = OBJ_VAL(out);
    return true;
}

static bool native_reduce_list(int arg_count, Value* args, Value* result) {
    if (arg_count != 3) { fprintf(stderr, "JTS GO: reduce_list() expects (list, function, initial)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "reduce_list", &list)) return false;
    Value acc = args[2];
    for (int i = 0; i < list->count; i++) {
        Value call_args[2] = {acc, list->values[i]};
        Value next;
        if (!vm_invoke_with_args(args[1], call_args, 2, &next)) return false;
        acc = next;
    }
    *result = acc;
    return true;
}

static bool native_sort_by(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: sort_by() expects (list, key function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "sort_by", &list)) return false;
    int n = list->count;
    Value* keys = NULL;
    int* order = NULL;
    if (n > 0) {
        keys = (Value*)malloc(sizeof(Value) * (size_t)n);
        order = (int*)malloc(sizeof(int) * (size_t)n);
        if (keys == NULL || order == NULL) { free(keys); free(order); return false; }
        for (int i = 0; i < n; i++) {
            order[i] = i;
            if (!vm_invoke_with_args(args[1], &list->values[i], 1, &keys[i])) {
                free(keys); free(order);
                return false;
            }
        }
        /* stable insertion sort on indices by key */
        for (int i = 1; i < n; i++) {
            int cur = order[i];
            int j = i - 1;
            while (j >= 0 && jts_compare_values(keys[order[j]], keys[cur]) > 0) {
                order[j + 1] = order[j];
                j--;
            }
            order[j + 1] = cur;
        }
    }
    ObjList* out = new_list();
    for (int i = 0; i < n; i++) list_append(out, list->values[order[i]]);
    free(keys);
    free(order);
    *result = OBJ_VAL(out);
    return true;
}

static bool jts_min_max_by(int arg_count, Value* args, Value* result, bool want_max, const char* fname) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: %s() expects (list, key function)\n", fname); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], fname, &list)) return false;
    if (list->count == 0) {
        native_set_last_error("%s(): empty list", fname);
        fprintf(stderr, "JTS GO: %s(): empty list\n", fname);
        return false;
    }
    int best = 0;
    Value best_key;
    if (!vm_invoke_with_args(args[1], &list->values[0], 1, &best_key)) return false;
    for (int i = 1; i < list->count; i++) {
        Value key;
        if (!vm_invoke_with_args(args[1], &list->values[i], 1, &key)) return false;
        int cmp = jts_compare_values(key, best_key);
        if (want_max ? cmp > 0 : cmp < 0) {
            best = i;
            best_key = key;
        }
    }
    *result = list->values[best];
    return true;
}

static bool native_min_by(int arg_count, Value* args, Value* result) {
    return jts_min_max_by(arg_count, args, result, false, "min_by");
}

static bool native_max_by(int arg_count, Value* args, Value* result) {
    return jts_min_max_by(arg_count, args, result, true, "max_by");
}

static bool native_find_index(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: find_index() expects (list, function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "find_index", &list)) return false;
    for (int i = 0; i < list->count; i++) {
        bool found;
        if (!jts_call_predicate(args[1], list->values[i], &found)) return false;
        if (found) {
            *result = NUMBER_VAL(i);
            return true;
        }
    }
    *result = NUMBER_VAL(-1);
    return true;
}

static bool native_any_match(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: any_match() expects (list, function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "any_match", &list)) return false;
    for (int i = 0; i < list->count; i++) {
        bool found;
        if (!jts_call_predicate(args[1], list->values[i], &found)) return false;
        if (found) { *result = BOOL_VAL(true); return true; }
    }
    *result = BOOL_VAL(false);
    return true;
}

static bool native_all_match(int arg_count, Value* args, Value* result) {
    if (arg_count != 2) { fprintf(stderr, "JTS GO: all_match() expects (list, function)\n"); return false; }
    ObjList* list;
    if (!jts_check_list_and_fn(args[0], args[1], "all_match", &list)) return false;
    for (int i = 0; i < list->count; i++) {
        bool ok;
        if (!jts_call_predicate(args[1], list->values[i], &ok)) return false;
        if (!ok) { *result = BOOL_VAL(false); return true; }
    }
    *result = BOOL_VAL(true);
    return true;
}

static bool native_type_params(int arg_count, Value* args, Value* result) {
    if (arg_count != 1) { fprintf(stderr, "JTS GO: type_params() expects 1 argument\n"); return false; }
    ObjFunction* fn = NULL;
    if (IS_CLOSURE(args[0])) fn = AS_CLOSURE(args[0])->function;
    else if (IS_FUNCTION(args[0])) fn = AS_FUNCTION(args[0]);
    if (fn == NULL) {
        native_set_last_error("type_params(): expected a function");
        fprintf(stderr, "JTS GO: type_params(): expected a function\n");
        return false;
    }
    ObjList* out = new_list();
    for (int i = 0; i < fn->type_param_count; i++) {
        list_append(out, OBJ_VAL(fn->type_params[i]));
    }
    *result = OBJ_VAL(out);
    return true;
}

static bool native_profile_start(int arg_count, Value* args, Value* result) {
    (void)args;
    if (arg_count != 0) { fprintf(stderr, "JTS GO: profile_start() expects 0 arguments\n"); return false; }
    vm_profile_reset();
    vm_profile_set_enabled(true);
    *result = BOOL_VAL(true);
    return true;
}

static bool native_profile_stop(int arg_count, Value* args, Value* result) {
    (void)args;
    if (arg_count != 0) { fprintf(stderr, "JTS GO: profile_stop() expects 0 arguments\n"); return false; }
    vm_profile_set_enabled(false);
    *result = BOOL_VAL(true);
    return true;
}

static bool native_profile_reset(int arg_count, Value* args, Value* result) {
    (void)args;
    if (arg_count != 0) { fprintf(stderr, "JTS GO: profile_reset() expects 0 arguments\n"); return false; }
    vm_profile_reset();
    *result = BOOL_VAL(true);
    return true;
}

static bool native_profile_report(int arg_count, Value* args, Value* result) {
    (void)args;
    if (arg_count > 1) { fprintf(stderr, "JTS GO: profile_report() expects 0 or 1 arguments\n"); return false; }
    int limit = 0;
    if (arg_count == 1) {
        if (!IS_NUMERIC(args[0])) {
            native_set_last_error("profile_report(): limit must be a number");
            fprintf(stderr, "JTS GO: profile_report(): limit must be a number\n");
            return false;
        }
        limit = (int)AS_NUMERIC(args[0]);
    }
    char* report = vm_profile_report_top(limit);
    if (report == NULL) {
        *result = OBJ_VAL(copy_string("", 0));
        return true;
    }
    *result = OBJ_VAL(copy_string(report, (int)strlen(report)));
    free(report);
    return true;
}

typedef struct {
    const char* name;
    int arity;
    bool (*function)(int arg_count, Value* args, Value* result);
} NativeDef;

static NativeDef native_functions[] = {
    {"say", -1, native_print},
    {"ask", -1, native_input},
    {"len",    1, native_len},
    {"type",   1, native_type},
    {"append", 2, native_append},
    {"number", 1, native_number},
    {"str",    1, native_string},
    {"string", 1, native_string},
    {"math",   2, native_math},
    {"tensor", 1, native_tensor},
    {"matrix", -1, native_matrix},
    {"matmul", 2, native_matmul},
    {"sigmoid", 1, native_sigmoid},
    {"relu",  1, native_relu},
    {"mse",   2, native_mse},
    {"http_server", -1, native_http_server},
    {"http_route",  4, native_http_route},
    {"http_start",  1, native_http_start},
    {"http_request", -1, native_http_request},
    {"http_body", 0, native_http_body},
    {"sqrt",   1, native_sqrt},
    {"file_exists", 1, native_file_exists},
    {"sin",    1, native_sin},
    {"cos",    1, native_cos},
    {"tan",    1, native_tan},
    {"log",    1, native_log},
    {"exp",    1, native_exp},
    // String methods
    {"upper", 1, native_upper},
    {"lower", 1, native_lower},
    {"trim", 1, native_trim},
    {"split", 2, native_split},
    {"contains", 2, native_contains},
    {"replace", 3, native_replace},
    {"substring", -1, native_substring},
    {"starts_with", 2, native_starts_with},
    {"ends_with", 2, native_ends_with},
    {"length", 1, native_length},
    // List ops
    {"remove", 2, native_remove},
    {"pop", -1, native_pop},
    {"sort", -1, native_sort},
    // Range
    {"range", -1, native_range},
    // Math
    {"abs", 1, native_abs},
    {"min", -1, native_min},
    {"max", -1, native_max},
    {"sum", 1, native_sum},
    {"pow", 2, native_pow},
    {"round", -1, native_round},
    {"floor", 1, native_floor},
    {"ceil", 1, native_ceil},
    {"rand", 0, native_rand},
    {"randint", 2, native_randint},
    {"seed", 1, native_seed},
    {"shuffle", 1, native_shuffle},
    // Conversions
    {"int", 1, native_int},
    {"float", 1, native_float},
    {"bool", 1, native_bool},
    // String methods
    {"find", 2, native_find},
    {"count", 2, native_count},
    {"capitalize", 1, native_capitalize},
    {"title", 1, native_title},
    {"swapcase", 1, native_swapcase},
    {"is_digit", 1, native_is_digit},
    {"is_alpha", 1, native_is_alpha},
    {"is_alnum", 1, native_is_alnum},
    {"is_space", 1, native_is_space},
    {"is_upper", 1, native_is_upper},
    {"is_lower", 1, native_is_lower},
    {"zfill", 2, native_zfill},
    {"ljust", -1, native_ljust},
    {"rjust", -1, native_rjust},
    {"center", -1, native_center},
    {"join", 2, native_join},
    {"lstrip", 1, native_lstrip},
    {"rstrip", 1, native_rstrip},
    {"splitlines", 1, native_splitlines},
    {"format", -1, native_format},
    // List methods
    {"insert", 3, native_list_insert},
    {"extend", 2, native_list_extend},
    {"clear", 1, native_list_clear},
    {"copy", 1, native_list_copy},
    {"reverse", 1, native_list_reverse},
    {"index", 2, native_list_index},
    // Set operations
    {"set", 1, native_set},
    {"list", 1, native_list_convert},
    {"set_add", 2, native_set_add},
    {"add", 2, native_add},
    {"set_remove", 2, native_set_remove},
    {"set_contains", 2, native_set_contains},
    {"set_union", 2, native_set_union},
    {"set_intersection", 2, native_set_intersection},
    {"set_difference", 2, native_set_difference},
    // Dict methods
    {"keys", 1, native_dict_keys},
    {"values", 1, native_dict_values},
    {"items", 1, native_dict_items},
    {"get", -1, native_dict_get},
    {"has", 2, native_dict_has},
    {"update", 2, native_dict_update},
    // JSON
    {"json_parse", 1, native_json_parse},
    {"json_stringify", 1, native_json_stringify},
    // Time
    {"now", 0, native_now},
    {"sleep", 1, native_sleep},
    {"strftime", -1, native_strftime},
    // OS
    {"env", 1, native_env},
    {"args", 0, native_args},
    {"exit", -1, native_exit},
    {"cwd", 0, native_cwd},
    // File I/O
    {"read_file", 1, native_read_file},
    {"write_file", 2, native_write_file},
    // Import
    {"import_file", 1, native_import_file},
    {"bring_scroll", 1, native_bring_scroll},
    // Generator
    {"next", 1, native_next},
    {"list_dir", 1, native_list_dir},
    {"is_dir", 1, native_is_dir},
    {"path_exists", 1, native_path_exists},
    {"make_dir", 1, native_make_dir},
    {"remove_path", 1, native_remove_path},
    {"file_size", 1, native_file_size},
    {"time_ms", 0, native_time_ms},
    {"clock_ms", 0, native_clock_ms},
    {"ffi_load", 1, native_ffi_load},
    {"ffi_func", 2, native_ffi_func},
    {"ffi_call_i", -1, native_ffi_call_i},
    {"ffi_call_s", -1, native_ffi_call_s},
    {"ffi_free", 1, native_ffi_free},
    {"error_new", 2, native_error_new},
    {"error_type", 1, native_error_type},
    {"error_message", 1, native_error_message},
    {"atomic_new", 1, native_atomic_new},
    {"atomic_get", 1, native_atomic_get},
    {"atomic_set", 2, native_atomic_set},
    {"atomic_add", 2, native_atomic_add},
    {"atomic_inc", 1, native_atomic_inc},
    {"atomic_dec", 1, native_atomic_dec},
    {"thread_spawn", -1, native_thread_spawn},
    {"thread_join", 1, native_thread_join},
    {"thread_yield", 0, native_thread_yield},
    {"typed_list", 1, native_typed_list},
    {"typed_append", 2, native_typed_append},
    {"typed_get", 2, native_typed_get},
    {"typed_len", 1, native_typed_len},
    {"typed_list_set", 3, native_typed_list_set},
    {"typed_dict", 1, native_typed_dict},
    {"typed_dict_set", 3, native_typed_dict_set},
    {"typed_dict_get", 2, native_typed_dict_get},
    {"typed_set", 1, native_typed_set},
    {"typed_set_add", 2, native_typed_set_add},
    {"typed_set_contains", 2, native_typed_set_contains},
    {"regex_search", -1, native_regex_search},
    {"regex_match", -1, native_regex_match},
    {"regex_find", -1, native_regex_find},
    {"regex_find_all", -1, native_regex_find_all},
    {"regex_replace", -1, native_regex_replace},
    {"regex_split", -1, native_regex_split},
    {"map_list", 2, native_map_list},
    {"filter_list", 2, native_filter_list},
    {"reduce_list", 3, native_reduce_list},
    {"sort_by", 2, native_sort_by},
    {"min_by", 2, native_min_by},
    {"max_by", 2, native_max_by},
    {"find_index", 2, native_find_index},
    {"any_match", 2, native_any_match},
    {"all_match", 2, native_all_match},
    {"type_params", 1, native_type_params},
    {"profile_start", 0, native_profile_start},
    {"profile_stop", 0, native_profile_stop},
    {"profile_reset", 0, native_profile_reset},
    {"profile_report", -1, native_profile_report},
    {NULL,     0, NULL}
};

/* Native dispatch used to linearly scan ~185 names with strcmp on every
   call, penalizing late-table natives (regex_*, typed_*, profile_*).
   A small open-addressing hash index (built once) makes lookup O(1). */
#define NATIVE_HASH_SIZE 1024
static int native_hash_table[NATIVE_HASH_SIZE]; /* index+1, 0 = empty */
static bool native_hash_built = false;

static unsigned native_name_hash(const char* s) {
    unsigned h = 2166136261u;
    while (*s != '\0') {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

static void native_build_hash(void) {
    if (native_hash_built) return;
    for (int i = 0; i < NATIVE_HASH_SIZE; i++) native_hash_table[i] = 0;
    for (int i = 0; native_functions[i].name != NULL; i++) {
        unsigned slot = native_name_hash(native_functions[i].name) % NATIVE_HASH_SIZE;
        while (native_hash_table[slot] != 0) {
            slot = (slot + 1) % NATIVE_HASH_SIZE;
        }
        native_hash_table[slot] = i + 1;
    }
    native_hash_built = true;
}

static int native_lookup_index(const char* name) {
    if (!native_hash_built) native_build_hash();
    unsigned slot = native_name_hash(name) % NATIVE_HASH_SIZE;
    while (native_hash_table[slot] != 0) {
        int idx = native_hash_table[slot] - 1;
        if (strcmp(name, native_functions[idx].name) == 0) return idx;
        slot = (slot + 1) % NATIVE_HASH_SIZE;
    }
    return -1;
}

void register_native_functions(void) {
    // Native functions are dispatched by name from OP_CALL; build the
    // hash index once (the table is static for the process lifetime).
    native_build_hash();
}

bool native_exists(const char* name) {
    return native_lookup_index(name) >= 0;
}

bool call_native(const char* name, int arg_count, Value* args, Value* result) {
    native_error_buf[0] = '\0';
    int idx = native_lookup_index(name);
    if (idx >= 0) {
        if (native_functions[idx].arity >= 0 &&
            arg_count != native_functions[idx].arity) {
            native_set_last_error("JTS GO: %s() expects %d arguments but got %d.",
                    name, native_functions[idx].arity, arg_count);
            fprintf(stderr, "JTS GO: %s() expects %d arguments but got %d.\n",
                    name, native_functions[idx].arity, arg_count);
            return false;
        }
        return native_functions[idx].function(arg_count, args, result);
    }
#ifdef __EMSCRIPTEN__
    return false;
#else
    return call_gui_native(name, arg_count, args, result);
#endif
}
