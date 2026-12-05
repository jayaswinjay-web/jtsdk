#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "vm/vm.h"
#include "vm/native.h"
#include "core/object.h"
#include "core/memory.h"
#include "core/table.h"
#include "compiler/compiler.h"

#ifdef DEBUG_TRACE_EXECUTION
#include "vm/debug.h"
#endif

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <pthread.h>
#endif

VM vm;

/* --- VM serialization lock (GIL-style) ---
   The VM is a single global state. OS threads (thread_spawn) execute
   JTS code only while holding this recursive lock; the running thread
   releases it in sleep/thread_yield/thread_join so other threads can
   progress. In the browser build there are no OS threads (spawn runs
   synchronously) and the lock is a no-op counter. */
static _Thread_local int vm_tls_depth = 0;

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
static CRITICAL_SECTION vm_cs;
static volatile LONG vm_cs_state = 0; /* 0=uninit 1=initting 2=ready */
static void vm_cs_ensure(void) {
    for (;;) {
        LONG st = InterlockedCompareExchange(&vm_cs_state, 0, 0);
        if (st == 2) return;
        if (st == 0 && InterlockedCompareExchange(&vm_cs_state, 1, 0) == 0) {
            InitializeCriticalSection(&vm_cs);
            InterlockedExchange(&vm_cs_state, 2);
            return;
        }
        Sleep(0);
    }
}
static void vm_mutex_lock(void) { vm_cs_ensure(); EnterCriticalSection(&vm_cs); }
static void vm_mutex_unlock(void) { LeaveCriticalSection(&vm_cs); }
#elif !defined(__EMSCRIPTEN__)
static pthread_mutex_t vm_mutex;
static pthread_once_t vm_mutex_once = PTHREAD_ONCE_INIT;
static void vm_mutex_once_init(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&vm_mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}
static void vm_mutex_lock(void) {
    pthread_once(&vm_mutex_once, vm_mutex_once_init);
    pthread_mutex_lock(&vm_mutex);
}
static void vm_mutex_unlock(void) { pthread_mutex_unlock(&vm_mutex); }
#endif

void vm_lock(void) {
#ifndef __EMSCRIPTEN__
    vm_mutex_lock();
#endif
    vm_tls_depth++;
}

void vm_unlock(void) {
    if (vm_tls_depth <= 0) return;
    vm_tls_depth--;
#ifndef __EMSCRIPTEN__
    vm_mutex_unlock();
#endif
}

int vm_release_all(void) {
    int saved = vm_tls_depth;
    while (vm_tls_depth > 0) vm_unlock();
    return saved;
}

void vm_reacquire_all(int saved) {
    while (vm_tls_depth < saved) vm_lock();
}

void vm_set_dirs(const char* program_dir, const char* install_dir) {
    static char pd[1024];
    static char id[1024];
    if (program_dir != NULL) {
        strncpy(pd, program_dir, sizeof(pd) - 1);
        pd[sizeof(pd) - 1] = '\0';
        vm.program_dir = pd;
    } else {
        vm.program_dir = NULL;
    }
    if (install_dir != NULL) {
        strncpy(id, install_dir, sizeof(id) - 1);
        id[sizeof(id) - 1] = '\0';
        vm.install_dir = id;
    } else {
        vm.install_dir = NULL;
    }
}

static void reset_stack(void) {
    vm.stack_top = vm.stack;
    vm.frame_count = 0;
    vm.handler_count = 0;
    vm.open_upvalues = NULL;
}

void init_vm(void) {
    reset_stack();
    init_table(&vm.globals);
    init_table(&vm.strings);
    init_table(&vm.scrolls_loaded);
    vm.objects = NULL;
    vm.open_upvalues = NULL;
    vm.callback_boundary_count = 0;
    register_native_functions();

    vm.debug_enabled = false;
    vm.profile_enabled = false;
    vm.profile_total_instructions = 0;
    vm.debug_mode = DEBUG_NONE;
    vm.debug_step_frame_depth = 0;
    vm.debug_step_offset = 0;
    vm.debug_paused = false;
    vm.debug_just_stopped = false;
    vm.debug_resume_skip = false;
    vm.debug_stop_line = 0;
    vm.debug_stop_reason = NULL;
    vm.debug_source = NULL;
    vm.debug_source_length = 0;

    const char* native_names[] = {
        "say", "ask", "str", "string", "tensor", "matrix", "matmul", "sigmoid", "relu", "mse",
        "http_server", "http_route", "http_start", "http_request", "sqrt", "math",
        "sin", "cos", "tan", "log", "exp",
        "upper", "lower", "trim", "split", "contains", "replace",
        "substring", "starts_with", "ends_with", "length",
        "remove", "pop", "sort",
        "read_file", "write_file", "import_file", "file_exists",
        "range", "abs", "min", "max", "sum", "pow", "round",
        "floor", "ceil", "rand", "randint", "seed", "shuffle",
        "int", "float", "bool",
        "find", "count", "capitalize", "title", "swapcase",
        "is_digit", "is_alpha", "is_alnum", "is_space", "is_upper", "is_lower",
        "zfill", "ljust", "rjust", "center", "join", "lstrip", "rstrip", "splitlines",
        "format",
        "insert", "extend", "clear", "copy", "reverse", "index",
        "keys", "values", "items", "get", "has", "update",
        "set", "list", "set_add", "set_remove", "set_contains", "set_union", "set_intersection", "set_difference",
        "json_parse", "json_stringify",
        "now", "sleep", "strftime",
        "env", "args", "exit", "cwd",
        "list_dir", "is_dir", "path_exists", "make_dir", "remove_path", "file_size",
        "time_ms", "clock_ms",
        "ffi_load", "ffi_func", "ffi_call_i", "ffi_call_s", "ffi_free",
        "error_new", "error_type", "error_message",
        "atomic_new", "atomic_get", "atomic_set", "atomic_add", "atomic_inc", "atomic_dec",
        "thread_spawn", "thread_join", "thread_yield",
        "typed_list", "typed_append", "typed_get", "typed_len", "typed_list_set",
        "typed_dict", "typed_dict_set", "typed_dict_get",
        "typed_set", "typed_set_add", "typed_set_contains",
        "regex_search", "regex_match", "regex_find", "regex_find_all", "regex_replace", "regex_split",
        "map_list", "filter_list", "reduce_list", "sort_by", "min_by", "max_by",
        "find_index", "any_match", "all_match", "type_params",
        "profile_start", "profile_stop", "profile_reset", "profile_report",
        "next",
        "win", "btn", "lbl", "txt", "on", "show", "set_text", "get_text",
        "chk", "is_checked", "set_checked", "slider", "slider_value", "set_slider",
        "pbar", "set_progress", "combo", "combo_add", "combo_text", "combo_set", "combo_count",
        "set_enabled", "set_visible", "on_change", "close_win",
        "http_body",
        NULL
    };
    for (int i = 0; native_names[i] != NULL; i++) {
        ObjString* name = copy_string(native_names[i], (int)strlen(native_names[i]));
        push(OBJ_VAL(name));
        table_set(&vm.globals, name, OBJ_VAL(name));
        pop();
    }

    ObjString* pi_name = copy_string("pi", 2);
    push(OBJ_VAL(pi_name));
    table_set(&vm.globals, pi_name, NUMBER_VAL(3.14159265358979323846));
    pop();
    ObjString* e_name = copy_string("e", 1);
    push(OBJ_VAL(e_name));
    table_set(&vm.globals, e_name, NUMBER_VAL(2.71828182845904523536));
    pop();
}

void free_vm(void) {
    free_table(&vm.globals);
    free_table(&vm.strings);
    free_table(&vm.scrolls_loaded);
    free_objects();
    if (vm.debug_source) {
        free(vm.debug_source);
        vm.debug_source = NULL;
    }
}

void push(Value value) {
    *vm.stack_top = value;
    vm.stack_top++;
}

Value pop(void) {
    vm.stack_top--;
    return *vm.stack_top;
}

static Value peek(int distance) {
    return vm.stack_top[-1 - distance];
}

static bool is_falsey(Value value) {
    if (IS_VOID(value)) return true;
    if (IS_BOOL(value)) return !AS_BOOL(value);
    if (IS_NUMBER(value)) return AS_NUMBER(value) == 0;
    if (IS_INT(value)) return AS_INT(value) == 0;
    if (IS_STRING(value)) return AS_STRING(value)->length == 0;
    if (IS_LIST(value)) return AS_LIST(value)->count == 0;
    if (IS_SET(value)) return AS_SET(value)->count == 0;
    if (IS_DICT(value)) return AS_DICT(value)->entries.count == 0;
    return false;
}

static void runtime_error(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputs("\n", stderr);

    for (int i = vm.frame_count - 1; i >= 0; i--) {
        CallFrame* frame = &vm.frames[i];
        ObjFunction* function = frame->function;
        size_t instruction = frame->ip - function->chunk.code - 1;
        fprintf(stderr, "[line %d] in ",
                function->chunk.lines[instruction]);
        if (function->name != NULL) {
            fprintf(stderr, "%s()\n", function->name->chars);
        } else {
            fprintf(stderr, "script\n");
        }
    }

    reset_stack();
}

/* Catchable runtime error: if a try handler is active, unwinding to the
   catch block with the formatted message pushed as the error value and
   returns true (caller should break out of the current opcode). If no
   handler is active, prints the error + stack trace (like runtime_error)
   and returns false (caller should return INTERPRET_RUNTIME_ERROR). */
static bool raise_error(CallFrame** frame_ptr, const char* format, ...) {
    char msg[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(msg, sizeof(msg), format, args);
    va_end(args);

    if (vm.handler_count > 0 && frame_ptr != NULL && *frame_ptr != NULL) {
        Value err = OBJ_VAL(copy_string(msg, (int)strlen(msg)));
        ExceptionHandler handler = vm.handlers[--vm.handler_count];
        for (int i = handler.saved_frame_count; i < vm.frame_count; i++) {
            free(vm.frames[i].defers);
            vm.frames[i].defers = NULL;
            vm.frames[i].defer_count = 0;
            vm.frames[i].defer_capacity = 0;
        }
        vm.stack_top = handler.saved_stack_top;
        vm.frame_count = handler.saved_frame_count;
        *frame_ptr = &vm.frames[vm.frame_count - 1];
        (*frame_ptr)->ip = handler.handler_ip;
        (*frame_ptr)->scope_depth = handler.saved_scope_depth;
        (*frame_ptr)->destroy_pending = false;
        (*frame_ptr)->op_pending = false;
        (*frame_ptr)->op_pending_invert = false;
        push(err);
        return true;
    }

    fprintf(stderr, "%s\n", msg);
    for (int i = vm.frame_count - 1; i >= 0; i--) {
        CallFrame* f = &vm.frames[i];
        ObjFunction* function = f->function;
        size_t instruction = (size_t)(f->ip - function->chunk.code - 1);
        fprintf(stderr, "[line %d] in ", function->chunk.lines[instruction]);
        if (function->name != NULL) {
            fprintf(stderr, "%s()\n", function->name->chars);
        } else {
            fprintf(stderr, "script\n");
        }
    }
    reset_stack();
    return false;
}

/* ---- Class visibility helpers ----
   Methods: 0=public (plain name), 1=private ("\x02"+name), 2=protected
   ("\x03"+name), mangled by the compiler in the class method table.
   Fields: names starting with '_' are private. The accessing context
   is the owner class of the currently executing method (NULL outside
   any method). */
static ObjClass* jts_context_class(CallFrame* frame) {
    if (frame == NULL || frame->function == NULL) return NULL;
    return frame->function->owner_class;
}

static bool jts_class_is_subclass_of(ObjClass* klass, ObjClass* ancestor) {
    for (ObjClass* k = klass; k != NULL; k = k->superclass) {
        if (k == ancestor) return true;
    }
    return false;
}

static bool jts_same_class_family(ObjClass* a, ObjClass* b) {
    return a != NULL && b != NULL &&
           (jts_class_is_subclass_of(a, b) || jts_class_is_subclass_of(b, a));
}

static bool jts_find_method(ObjClass* klass, ObjString* name, Value* out, int* vis_out) {
    if (klass == NULL) return false;
    if (table_get(&klass->methods, name, out)) { *vis_out = 0; return true; }
    if (name->length < 250) {
        char buf[256];
        buf[0] = '\x04';
        memcpy(buf + 1, name->chars, (size_t)name->length);
        ObjString* vk = copy_string(buf, name->length + 1);
        if (table_get(&klass->methods, vk, out)) { *vis_out = 0; return true; }
        buf[0] = '\x02';
        memcpy(buf + 1, name->chars, (size_t)name->length);
        ObjString* pk = copy_string(buf, name->length + 1);
        if (table_get(&klass->methods, pk, out)) { *vis_out = 1; return true; }
        buf[0] = '\x03';
        pk = copy_string(buf, name->length + 1);
        if (table_get(&klass->methods, pk, out)) { *vis_out = 2; return true; }
    }
    return false;
}

static bool jts_method_accessible(ObjClass* klass, ObjClass* context, int vis) {
    if (vis == 0) return true;
    if (context == NULL) return false;
    if (vis == 1) return context == klass;
    return jts_same_class_family(context, klass);
}

static bool jts_field_is_private(ObjString* name) {
    return name->length > 0 && name->chars[0] == '_';
}

static bool jts_has_destroy_method(ObjInstance* inst, Value* out) {
    int vis;
    return jts_find_method(inst->klass, copy_string("destroy", 7), out, &vis);
}

bool jts_call_destroy_if_needed(Obj* obj) {
    if (obj == NULL || obj->type != OBJ_INSTANCE) return false;
    ObjInstance* inst = (ObjInstance*)obj;
    if (inst->finalized) return false;
    Value method;
    if (!jts_has_destroy_method(inst, &method)) return false;
    inst->finalized = true;
    Value self = OBJ_VAL(obj);
    Value out = VOID_VAL;
    vm_invoke_with_args(method, &self, 1, &out);
    return true;
}

static bool call(Value callee, int arg_count);
static char last_call_error[1024];

/* ---- Generic function type categories ----
   Runtime type categories used for annotation checking. Integral
   numbers categorize as "int" (so 2.0 matches int annotations). */
static const char* jts_type_category(Value v) {
    if (IS_INT(v)) return "int";
    if (IS_NUMBER(v)) {
        double d = AS_NUMBER(v);
        return (d == floor(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0) ? "int" : "number";
    }
    if (IS_STRING(v)) return "string";
    if (IS_BOOL(v)) return "bool";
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

static bool jts_category_matches(const char* ann, Value v) {
    if (strcmp(ann, "any") == 0) return true;
    if (strcmp(ann, "int") == 0 || strcmp(ann, "integer") == 0) return strcmp(jts_type_category(v), "int") == 0;
    if (strcmp(ann, "number") == 0) return IS_NUMERIC(v);
    if (strcmp(ann, "bool") == 0 || strcmp(ann, "boolean") == 0) return IS_BOOL(v);
    return strcmp(ann, jts_type_category(v)) == 0;
}

static int jts_type_param_index(ObjFunction* fn, const char* ann) {
    for (int i = 0; i < fn->type_param_count; i++) {
        if (strcmp(fn->type_params[i]->chars, ann) == 0) return i;
    }
    return -1;
}

/* ---- Operator overloading dispatch ----
   Binary: try left instance's left_name method with (left, right);
   else right instance's right_name method with (right, left).
   Returns 0=not handled, 1=call started (result pending on stack),
   2=error raised and caught (jump to handler), -1=fatal uncaught. */
static int jts_try_binary_op(CallFrame** frame_ptr, const char* left_name,
                             const char* right_name, int pending_mode) {
    CallFrame* frame = *frame_ptr;
    Value right = peek(0);
    Value left = peek(1);
    Value method;
    int vis = 0;
    bool swapped = false;
    bool found = false;
    if (IS_INSTANCE(left) && left_name != NULL &&
        jts_find_method(AS_INSTANCE(left)->klass, copy_string(left_name, (int)strlen(left_name)), &method, &vis) &&
        jts_method_accessible(AS_INSTANCE(left)->klass, jts_context_class(frame), vis)) {
        found = true;
    } else if (right_name != NULL && IS_INSTANCE(right) &&
        jts_find_method(AS_INSTANCE(right)->klass, copy_string(right_name, (int)strlen(right_name)), &method, &vis) &&
        jts_method_accessible(AS_INSTANCE(right)->klass, jts_context_class(frame), vis)) {
        found = true;
        swapped = true;
    }
    if (!found) return 0;
    Value first = swapped ? right : left;
    Value second = swapped ? left : right;
    pop();
    pop();
    push(method);
    push(first);
    push(second);
    if (!call(method, 2)) {
        if (raise_error(frame_ptr, "%s", last_call_error[0] ? last_call_error : "Call failed.")) return 2;
        return -1;
    }
    frame->ip--;
    frame->op_pending = true;
    frame->op_pending_invert = (pending_mode == 2);
    *frame_ptr = &vm.frames[vm.frame_count - 1];
    return 1;
}

static int jts_try_unary_op(CallFrame** frame_ptr, const char* op_name) {
    CallFrame* frame = *frame_ptr;
    Value v = peek(0);
    if (!IS_INSTANCE(v)) return 0;
    Value method;
    int vis = 0;
    if (!jts_find_method(AS_INSTANCE(v)->klass, copy_string(op_name, (int)strlen(op_name)), &method, &vis) ||
        !jts_method_accessible(AS_INSTANCE(v)->klass, jts_context_class(frame), vis)) {
        return 0;
    }
    pop();
    push(method);
    push(v);
    if (!call(method, 1)) {
        if (raise_error(frame_ptr, "%s", last_call_error[0] ? last_call_error : "Call failed.")) return 2;
        return -1;
    }
    frame->ip--;
    frame->op_pending = true;
    frame->op_pending_invert = false;
    *frame_ptr = &vm.frames[vm.frame_count - 1];
    return 1;
}

bool jts_instance_string_value(Value value, Value* out) {
    if (!IS_INSTANCE(value)) return false;
    ObjInstance* inst = AS_INSTANCE(value);
    Value method;
    int vis = 0;
    if (!jts_find_method(inst->klass, copy_string("_str", 4), &method, &vis)) return false;
    ObjClass* context = vm.frame_count > 0 ? jts_context_class(&vm.frames[vm.frame_count - 1]) : NULL;
    if (!jts_method_accessible(inst->klass, context, vis)) return false;
    Value self = value;
    return vm_invoke_with_args(method, &self, 1, out);
}

static bool int64_add_overflow(int64_t a, int64_t b) {
    return (b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b);
}
static bool int64_sub_overflow(int64_t a, int64_t b) {
    return (b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b);
}
static bool int64_mul_overflow(int64_t a, int64_t b) {
    if (a == 0 || b == 0) return false;
    uint64_t ua = a < 0 ? (uint64_t)(-(a + 1)) + 1 : (uint64_t)a;
    uint64_t ub = b < 0 ? (uint64_t)(-(b + 1)) + 1 : (uint64_t)b;
    uint64_t limit = ((a < 0) == (b < 0)) ? (uint64_t)INT64_MAX : (uint64_t)INT64_MAX + 1;
    return ua > limit / ub;
}

static bool value_to_int64_exact(Value v, int64_t* out) {
    if (IS_INT(v)) { *out = AS_INT(v); return true; }
    if (IS_NUMBER(v)) {
        double d = AS_NUMBER(v);
        if (d == floor(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            *out = (int64_t)d;
            return true;
        }
    }
    return false;
}

static ObjUpvalue* capture_upvalue(Value* local) {
    ObjUpvalue* prev_upvalue = NULL;
    ObjUpvalue* upvalue = vm.open_upvalues;
    while (upvalue != NULL && upvalue->location > local) {
        prev_upvalue = upvalue;
        upvalue = upvalue->next;
    }
    if (upvalue != NULL && upvalue->location == local) {
        return upvalue;
    }
    ObjUpvalue* created_upvalue = new_upvalue(local);
    created_upvalue->next = upvalue;
    if (prev_upvalue == NULL) {
        vm.open_upvalues = created_upvalue;
    } else {
        prev_upvalue->next = created_upvalue;
    }
    return created_upvalue;
}

static void close_upvalues(Value* last) {
    while (vm.open_upvalues != NULL && vm.open_upvalues->location >= last) {
        ObjUpvalue* upvalue = vm.open_upvalues;
        upvalue->closed = *upvalue->location;
        upvalue->location = &upvalue->closed;
        vm.open_upvalues = upvalue->next;
    }
}

static char last_call_error[1024] = "";

static void set_call_error(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(last_call_error, sizeof(last_call_error), format, args);
    va_end(args);
}

static bool call(Value callee, int arg_count) {
    last_call_error[0] = '\0';
    ObjClosure* closure = NULL;
    ObjFunction* function;
    if (IS_CLOSURE(callee)) {
        closure = AS_CLOSURE(callee);
        function = closure->function;
    } else if (IS_FUNCTION(callee)) {
        function = AS_FUNCTION(callee);
    } else {
        set_call_error("Can only call functions.");
        return false;
    }

    int min_arity = function->arity;
    int max_arity = function->max_arity;
    if (max_arity < min_arity) max_arity = min_arity;
    if (arg_count < min_arity || arg_count > max_arity) {
        if (min_arity == max_arity) {
            set_call_error("Expected %d arguments but got %d.",
                          min_arity, arg_count);
        } else {
            set_call_error("Expected %d to %d arguments but got %d.",
                          min_arity, max_arity, arg_count);
        }
        return false;
    }

    const char* inferred_types[8] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
    {
        int check_count = arg_count < 16 ? arg_count : 16;
        for (int i = 0; i < check_count; i++) {
            ObjString* ann = function->param_types[i];
            if (ann == NULL) continue;
            Value arg = vm.stack_top[-arg_count + i];
            int tp = jts_type_param_index(function, ann->chars);
            if (tp >= 0) {
                const char* cat = jts_type_category(arg);
                if (inferred_types[tp] == NULL) {
                    inferred_types[tp] = cat;
                } else if (strcmp(inferred_types[tp], cat) != 0) {
                    set_call_error("Generic type mismatch for parameter %d: expected %s (%s) but got %s",
                                   i + 1, ann->chars, inferred_types[tp], cat);
                    return false;
                }
            } else if (!jts_category_matches(ann->chars, arg)) {
                set_call_error("Type mismatch for parameter %d: expected %s but got %s",
                               i + 1, ann->chars, jts_type_category(arg));
                return false;
            }
        }
    }

    if (vm.profile_enabled) function->profile_calls++;

    if (vm.frame_count == FRAMES_MAX) {
        set_call_error("Stack overflow.");
        return false;
    }

    int padded = arg_count;
    if (max_arity > arg_count) {
        for (int i = arg_count; i < max_arity; i++) {
            push(VOID_VAL);
        }
        padded = max_arity;
    }

    // If the function is a generator, create a generator object instead of calling directly.
    if (function->is_generator) {
        // Create a closure for the function if we don't have one
        ObjClosure* gen_closure = closure;
        if (gen_closure == NULL) {
            gen_closure = new_closure(function);
        }
        ObjGenerator* generator = new_generator(gen_closure);
        // Store the arguments in the generator for later use.
        generator->arg_count = padded;
        generator->args = (Value*)malloc(sizeof(Value) * padded);
        if (generator->args == NULL) {
            set_call_error("Failed to allocate generator args");
            return false;
        }
        for (int i = 0; i < padded; i++) {
            generator->args[i] = vm.stack[vm.stack_top - vm.stack - padded + i];
        }
        // Pop the arguments and the callee from the stack.
        vm.stack_top -= padded + 1; // +1 for the callee
        push(OBJ_VAL(generator));
        return true;
    }

    CallFrame* frame = &vm.frames[vm.frame_count++];
    frame->closure = closure;
    frame->function = function;
    frame->ip = function->chunk.code;
    frame->arg_count = arg_count;
    frame->slots = vm.stack_top - padded - 1;
    frame->generator = NULL;
    frame->defers = NULL;
    frame->defer_count = 0;
    frame->defer_capacity = 0;
    frame->scope_depth = 0;
    frame->pending_result = VOID_VAL;
    frame->has_pending_return = false;
    frame->destroy_pending = false;
    frame->op_pending = false;
    frame->op_pending_invert = false;
    for (int gi = 0; gi < 8; gi++) frame->inferred_types[gi] = inferred_types[gi];
    return true;
}

void vm_set_debug_enabled(bool enabled) {
    vm.debug_enabled = enabled;
    if (enabled) {
        vm.debug_mode = DEBUG_CONTINUE;
    }
}

/* ---- Profiler ---- */

void vm_profile_set_enabled(bool enabled) {
    vm.profile_enabled = enabled;
}

bool vm_profile_is_enabled(void) {
    return vm.profile_enabled;
}

void vm_profile_reset(void) {
    vm.profile_total_instructions = 0;
    for (Obj* obj = objects; obj != NULL; obj = obj->next) {
        if (obj->type == OBJ_FUNCTION) {
            ObjFunction* fn = (ObjFunction*)obj;
            fn->profile_calls = 0;
            fn->profile_instructions = 0;
        }
    }
}

typedef struct {
    ObjFunction* fn;
    const char* name;
} ProfileEntry;

static int profile_entry_cmp(const void* a, const void* b) {
    const ProfileEntry* ea = (const ProfileEntry*)a;
    const ProfileEntry* eb = (const ProfileEntry*)b;
    if (ea->fn->profile_instructions != eb->fn->profile_instructions)
        return ea->fn->profile_instructions > eb->fn->profile_instructions ? -1 : 1;
    if (ea->fn->profile_calls != eb->fn->profile_calls)
        return ea->fn->profile_calls > eb->fn->profile_calls ? -1 : 1;
    return strcmp(ea->name, eb->name);
}

typedef struct {
    char* buf;
    size_t length;
    size_t capacity;
} ProfileBuffer;

static void profile_buffer_append(ProfileBuffer* pb, const char* fmt, ...) {
    char tmp[1024];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    if (n < 0) return;
    if ((size_t)n >= sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    size_t need = pb->length + (size_t)n + 1;
    if (need > pb->capacity) {
        size_t cap = pb->capacity == 0 ? 1024 : pb->capacity;
        while (cap < need) cap *= 2;
        char* nb = (char*)realloc(pb->buf, cap);
        if (nb == NULL) return;
        pb->buf = nb;
        pb->capacity = cap;
    }
    memcpy(pb->buf + pb->length, tmp, (size_t)n);
    pb->length += (size_t)n;
    pb->buf[pb->length] = '\0';
}

char* vm_profile_report_top(int limit) {
    int count = 0;
    for (Obj* obj = objects; obj != NULL; obj = obj->next) {
        if (obj->type == OBJ_FUNCTION) {
            ObjFunction* fn = (ObjFunction*)obj;
            if (fn->profile_calls > 0 || fn->profile_instructions > 0) count++;
        }
    }
    ProfileEntry* entries = NULL;
    if (count > 0) {
        entries = (ProfileEntry*)malloc(sizeof(ProfileEntry) * (size_t)count);
        if (entries == NULL) return NULL;
    }
    int idx = 0;
    for (Obj* obj = objects; obj != NULL; obj = obj->next) {
        if (obj->type != OBJ_FUNCTION) continue;
        ObjFunction* fn = (ObjFunction*)obj;
        if (fn->profile_calls <= 0 && fn->profile_instructions <= 0) continue;
        const char* name = (fn->name != NULL && fn->name->length > 0) ? fn->name->chars : "<script>";
        entries[idx].fn = fn;
        entries[idx].name = name;
        idx++;
    }
    if (count > 1) qsort(entries, (size_t)count, sizeof(ProfileEntry), profile_entry_cmp);

    ProfileBuffer pb;
    pb.buf = NULL;
    pb.length = 0;
    pb.capacity = 0;
    profile_buffer_append(&pb, "Profile report (top by instructions):\n");
    int show = count;
    if (limit > 0 && show > limit) show = limit;
    for (int i = 0; i < show; i++) {
        profile_buffer_append(&pb, "%s calls=%lld instructions=%lld\n",
                              entries[i].name,
                              entries[i].fn->profile_calls,
                              entries[i].fn->profile_instructions);
    }
    profile_buffer_append(&pb, "Total instructions: %lld\n", vm.profile_total_instructions);
    profile_buffer_append(&pb, "Functions profiled: %d\n", count);
    free(entries);
    if (pb.buf == NULL) {
        pb.buf = (char*)malloc(1);
        if (pb.buf != NULL) pb.buf[0] = '\0';
    }
    return pb.buf;
}

bool vm_is_debug_paused(void) {
    return vm.debug_paused;
}

void vm_debug_continue(void) {
    vm.debug_mode = DEBUG_CONTINUE;
    vm.debug_paused = false;
    vm.debug_resume_skip = true;
}

void vm_debug_step_in(void) {
    vm.debug_mode = DEBUG_STEP_IN;
    vm.debug_paused = false;
    vm.debug_resume_skip = false;
}

void vm_debug_step_over(void) {
    vm.debug_mode = DEBUG_STEP_OVER;
    vm.debug_step_frame_depth = vm.frame_count;
    vm.debug_paused = false;
    vm.debug_resume_skip = false;
}

void vm_debug_step_out(void) {
    vm.debug_mode = DEBUG_STEP_OUT;
    vm.debug_step_frame_depth = vm.frame_count;
    vm.debug_paused = false;
    vm.debug_resume_skip = false;
}

void vm_debug_pause(void) {
    vm.debug_mode = DEBUG_PAUSE;
    vm.debug_paused = false;
    vm.debug_resume_skip = true;
}

int vm_get_current_line(void) {
    /* If we just stopped, return the precise stop line computed during pause. */
    if (vm.debug_just_stopped && vm.debug_stop_line > 0) {
        return vm.debug_stop_line;
    }
    if (vm.frame_count == 0) return 0;
    CallFrame* frame = &vm.frames[vm.frame_count - 1];
    int offset = (int)(frame->ip - frame->function->chunk.code - 1);
    if (offset >= 0 && offset < frame->function->chunk.count) {
        return frame->function->chunk.lines[offset];
    }
    return 0;
}

const char* vm_get_current_file(void) {
    if (vm.frame_count == 0) return "<script>";
    CallFrame* frame = &vm.frames[vm.frame_count - 1];
    if (frame->function->name != NULL) {
        return frame->function->name->chars;
    }
    return "<script>";
}

const char* vm_get_debug_stop_reason(void) {
    return vm.debug_stop_reason ? vm.debug_stop_reason : "step";
}

void vm_set_breakpoints(Chunk* chunk, int* offsets, int count) {
    chunk_clear_all_breakpoints(chunk);
    for (int i = 0; i < count; i++) {
        chunk_set_breakpoint(chunk, offsets[i], true);
    }
}

void vm_get_stack_frame_names(const char** names, int* lines, int* count) {
    *count = vm.frame_count;
    for (int i = 0; i < vm.frame_count; i++) {
        CallFrame* frame = &vm.frames[i];
        if (frame->function->name != NULL) {
            names[i] = frame->function->name->chars;
        } else {
            names[i] = "<script>";
        }
        if (i == vm.frame_count - 1 && vm.debug_just_stopped && vm.debug_stop_line > 0) {
            lines[i] = vm.debug_stop_line;
            continue;
        }
        int offset = (int)(frame->ip - frame->function->chunk.code - 1);
        if (offset >= 0 && offset < frame->function->chunk.count) {
            lines[i] = frame->function->chunk.lines[offset];
        } else {
            lines[i] = 0;
        }
    }
}

void vm_get_variables(int frame_idx, const char** names, int* name_lengths, Value* values, int* count) {
    if (frame_idx < 0 || frame_idx >= vm.frame_count) {
        *count = 0;
        return;
    }

    CallFrame* frame = &vm.frames[frame_idx];
    ObjFunction* func = frame->function;

    /* Find the DebugFuncInfo matching this function by name. */
    DebugFuncInfo* match = NULL;
    for (int i = 0; i < func->chunk.debug_func_count; i++) {
        DebugFuncInfo* df = &func->chunk.debug_funcs[i];
        if (func->name != NULL && df->function_name != NULL &&
            df->function_name_length == (int)strlen(func->name->chars) &&
            strncmp(df->function_name, func->name->chars, df->function_name_length) == 0) {
            match = df;
            break;
        }
    }
    if (match == NULL && func->name == NULL && func->chunk.debug_func_count > 0) {
        /* <script> */
        match = &func->chunk.debug_funcs[0];
    }

    int idx = 0;

    if (match != NULL) {
        for (int i = 0; i < match->local_count && idx < 256; i++) {
            DebugLocal* local = &match->locals[i];
            int slot = local->slot;
            if (local->scope_depth == -1) continue; /* uninitialized */
            if (slot >= 0 && &frame->slots[slot] < vm.stack_top) {
                names[idx] = local->name;
                name_lengths[idx] = local->name_length;
                values[idx] = frame->slots[slot];
                idx++;
            }
        }
    }

    *count = idx;
}

void vm_get_globals(const char** names, Value* values, int* count, int* total) {
    int cap = *total;
    int idx = 0;

    for (int i = 0; i < vm.globals.capacity && idx < cap; i++) {
        Entry* entry = &vm.globals.entries[i];
        if (entry->key != NULL) {
            names[idx] = entry->key->chars;
            values[idx] = entry->value;
            idx++;
        }
    }

    *count = idx;
}

const char* vm_get_source(void) {
    if (vm.frame_count == 0) return NULL;
    CallFrame* frame = &vm.frames[vm.frame_count - 1];
    if (frame->function->chunk.source != NULL) {
        return frame->function->chunk.source;
    }
    return NULL;
}

int vm_get_source_length(void) {
    if (vm.frame_count == 0) return 0;
    CallFrame* frame = &vm.frames[vm.frame_count - 1];
    return frame->function->chunk.source_length;
}

static InterpretResult run_inner(void) {
    CallFrame* frame = &vm.frames[vm.frame_count - 1];

#define READ_BYTE() (*frame->ip++)
#define READ_SHORT() \
    (frame->ip += 2, (uint16_t)((frame->ip[-2] << 8) | frame->ip[-1]))
#define READ_CONSTANT() \
    (frame->function->chunk.constants.values[READ_BYTE()])
#define READ_STRING() AS_STRING(READ_CONSTANT())

#define BINARY_OP(valueType, op) \
    do { \
        if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) { \
            if (raise_error(&frame, "Operands must be numbers.")) { break; } \
            return INTERPRET_RUNTIME_ERROR; \
        } \
        double b = AS_NUMERIC(pop()); \
        double a = AS_NUMERIC(pop()); \
        push(valueType(a op b)); \
    } while (0)

    for (;;) {
        if (vm.profile_enabled) {
            frame->function->profile_instructions++;
            vm.profile_total_instructions++;
        }
        if (jts_memory_pressure()) collect_garbage();
#ifdef DEBUG_TRACE_EXECUTION
        int tr_off = (int)(frame->ip - frame->function->chunk.code);
        disassemble_instruction(&frame->function->chunk, tr_off);
        printf("stack:");
        for (Value* v = vm.stack; v < vm.stack_top; v++) {
            printf(" [");
            print_value(*v);
            printf("]");
        }
        printf("\n");
#endif
        if (vm.debug_enabled) {
            int current_offset = (int)(frame->ip - frame->function->chunk.code);
            int current_line = 0;
            if (current_offset >= 0 && current_offset < frame->function->chunk.count) {
                current_line = frame->function->chunk.lines[current_offset];
            }
            bool should_stop = false;

            if (vm.debug_mode == DEBUG_STEP_IN) {
                if (current_line != vm.debug_stop_line) {
                    should_stop = true;
                    vm.debug_stop_reason = "step";
                }
            } else if (vm.debug_mode == DEBUG_STEP_OVER) {
                if (vm.frame_count <= vm.debug_step_frame_depth &&
                    current_line != vm.debug_stop_line) {
                    should_stop = true;
                    vm.debug_stop_reason = "step";
                }
            } else if (vm.debug_mode == DEBUG_STEP_OUT) {
                if (vm.frame_count < vm.debug_step_frame_depth &&
                    current_line != vm.debug_stop_line) {
                    should_stop = true;
                    vm.debug_stop_reason = "step";
                }
            } else if (vm.debug_mode == DEBUG_CONTINUE || vm.debug_mode == DEBUG_PAUSE) {
                /* After resuming from a stop, skip breakpoint checks while we are
                   still on the line where we stopped (a line spans multiple
                   instructions, and the breakpoint would otherwise re-trigger). */
                bool on_stop_line = (vm.debug_resume_skip && current_line == vm.debug_stop_line);
                if (!on_stop_line) {
                    vm.debug_resume_skip = false;
                    if (chunk_has_breakpoint(&frame->function->chunk, current_offset)) {
                        should_stop = true;
                        vm.debug_stop_reason = "breakpoint";
                    }
                }
            }

            if (should_stop) {
                vm.debug_mode = DEBUG_NONE;
                vm.debug_paused = true;
                vm.debug_just_stopped = true;
                vm.debug_stop_line = current_line;
                return INTERPRET_OK;
            }
        }

        uint8_t instruction;
        switch (instruction = READ_BYTE()) {

        case OP_CONSTANT: {
            Value constant = READ_CONSTANT();
            push(constant);
            break;
        }

        case OP_VOID:     push(VOID_VAL); break;
        case OP_TRUE:    push(BOOL_VAL(true)); break;
        case OP_FALSE:   push(BOOL_VAL(false)); break;

        case OP_POP:     pop(); break;

        case OP_DEFINE_GLOBAL: {
            ObjString* name = READ_STRING();
            table_set(&vm.globals, name, peek(0));
            pop();
            break;
        }

        case OP_GET_GLOBAL: {
            ObjString* name = READ_STRING();
            Value value;
            if (!table_get(&vm.globals, name, &value)) {
                if (raise_error(&frame, "Undefined variable '%s'.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(value);
            break;
        }

        case OP_SET_GLOBAL: {
            ObjString* name = READ_STRING();
            table_set(&vm.globals, name, peek(0));
            break;
        }

        case OP_GET_LOCAL: {
            uint8_t slot = READ_BYTE();
            push(frame->slots[slot]);
            break;
        }

        case OP_SET_LOCAL: {
            uint8_t slot = READ_BYTE();
            frame->slots[slot] = peek(0);
            break;
        }

        case OP_ADD: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_add", "_radd", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (IS_STRING(peek(0)) && IS_STRING(peek(1))) {
                ObjString* b = AS_STRING(pop());
                ObjString* a = AS_STRING(pop());
                int length = a->length + b->length;
                char* chars = ALLOCATE(char, length + 1);
                memcpy(chars, a->chars, a->length);
                memcpy(chars + a->length, b->chars, b->length);
                chars[length] = '\0';
                push(OBJ_VAL(take_string(chars, length)));
            } else if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (int64_add_overflow(ai, bi)) push(NUMBER_VAL((double)ai + (double)bi));
                    else push(INT_VAL(ai + bi));
                } else {
                    push(NUMBER_VAL(AS_NUMERIC(av) + AS_NUMERIC(bv)));
                }
            } else if (IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                double b = AS_NUMERIC(pop());
                double a = AS_NUMERIC(pop());
                push(NUMBER_VAL(a + b));
            } else if (IS_NUMERIC(peek(0)) && IS_STRING(peek(1))) {
                Value num_val = pop();
                ObjString* str_val = AS_STRING(pop());
                Value str_num;
                if (IS_INT(num_val)) { char nb[32]; snprintf(nb, sizeof(nb), "%lld", (long long)AS_INT(num_val)); str_num = OBJ_VAL(copy_string(nb, (int)strlen(nb))); }
                else str_num = number_to_string(AS_NUMERIC(num_val));
                ObjString* s_num = AS_STRING(str_num);
                int length = str_val->length + s_num->length;
                char* chars = ALLOCATE(char, length + 1);
                memcpy(chars, str_val->chars, str_val->length);
                memcpy(chars + str_val->length, s_num->chars, s_num->length);
                chars[length] = '\0';
                push(OBJ_VAL(take_string(chars, length)));
            } else if (IS_STRING(peek(0)) && IS_NUMERIC(peek(1))) {
                ObjString* str_val = AS_STRING(pop());
                Value num_val = pop();
                Value str_num;
                if (IS_INT(num_val)) { char nb[32]; snprintf(nb, sizeof(nb), "%lld", (long long)AS_INT(num_val)); str_num = OBJ_VAL(copy_string(nb, (int)strlen(nb))); }
                else str_num = number_to_string(AS_NUMERIC(num_val));
                ObjString* s_num = AS_STRING(str_num);
                int length = s_num->length + str_val->length;
                char* chars = ALLOCATE(char, length + 1);
                memcpy(chars, s_num->chars, s_num->length);
                memcpy(chars + s_num->length, str_val->chars, str_val->length);
                chars[length] = '\0';
                push(OBJ_VAL(take_string(chars, length)));
            } else {
                if (raise_error(&frame, "Operands must be two numbers, two strings, or a string and a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            break;
        }

        case OP_SUBTRACT: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_sub", "_rsub", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (IS_SET(peek(0)) || IS_SET(peek(1))) {
                if (!IS_SET(peek(0)) || !IS_SET(peek(1))) {
                    if (raise_error(&frame, "Both operands must be sets for set difference.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                ObjSet* b = AS_SET(pop());
                ObjSet* a = AS_SET(pop());
                ObjSet* out = new_set();
                for (int i = 0; i < a->count; i++) {
                    if (!set_contains(b, a->values[i])) set_add(out, a->values[i]);
                }
                push(OBJ_VAL(out));
                break;
            }
            if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (int64_sub_overflow(ai, bi)) push(NUMBER_VAL((double)ai - (double)bi));
                    else push(INT_VAL(ai - bi));
                } else {
                    push(NUMBER_VAL(AS_NUMERIC(av) - AS_NUMERIC(bv)));
                }
                break;
            }
            BINARY_OP(NUMBER_VAL, -);
            break;
        }
        case OP_MULTIPLY: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_mul", "_rmul", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (IS_STRING(peek(0)) && IS_NUMERIC(peek(1))) {
                ObjString* str = AS_STRING(pop());
                Value num = pop();
                int n = (int)AS_NUMERIC(num);
                if (n < 0) n = 0;
                int total = str->length * n;
                if (total == 0 || n == 0) {
                    push(OBJ_VAL(copy_string("", 0)));
                } else {
                    char* chars = ALLOCATE(char, total + 1);
                    for (int i = 0; i < n; i++) {
                        memcpy(chars + i * str->length, str->chars, str->length);
                    }
                    chars[total] = '\0';
                    push(OBJ_VAL(take_string(chars, total)));
                }
                break;
            } else if (IS_NUMERIC(peek(0)) && IS_STRING(peek(1))) {
                Value num = pop();
                ObjString* str = AS_STRING(pop());
                int n = (int)AS_NUMERIC(num);
                if (n < 0) n = 0;
                int total = str->length * n;
                if (total == 0 || n == 0) {
                    push(OBJ_VAL(copy_string("", 0)));
                } else {
                    char* chars = ALLOCATE(char, total + 1);
                    for (int i = 0; i < n; i++) {
                        memcpy(chars + i * str->length, str->chars, str->length);
                    }
                    chars[total] = '\0';
                    push(OBJ_VAL(take_string(chars, total)));
                }
                break;
            }
            if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (int64_mul_overflow(ai, bi)) push(NUMBER_VAL((double)ai * (double)bi));
                    else push(INT_VAL(ai * bi));
                } else {
                    push(NUMBER_VAL(AS_NUMERIC(av) * AS_NUMERIC(bv)));
                }
                break;
            }
            BINARY_OP(NUMBER_VAL, *);
            break;
        }
        case OP_DIVIDE: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_div", "_rdiv", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (bi == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    if (ai == INT64_MIN && bi == -1) push(NUMBER_VAL(9223372036854775808.0));
                    else push(INT_VAL(ai / bi));
                } else {
                    double bd = AS_NUMERIC(bv);
                    if (bd == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    push(NUMBER_VAL(AS_NUMERIC(av) / bd));
                }
                break;
            }
            double b = AS_NUMERIC(pop());
            double a = AS_NUMERIC(pop());
            if (b == 0) {
                Value err = OBJ_VAL(copy_string("Division by zero.", 17));
                if (vm.handler_count > 0) {
                    ExceptionHandler handler = vm.handlers[--vm.handler_count];
                    vm.stack_top = handler.saved_stack_top;
                    vm.frame_count = handler.saved_frame_count;
                    frame = &vm.frames[vm.frame_count - 1];
                    frame->ip = handler.handler_ip;
                    frame->scope_depth = handler.saved_scope_depth;
                    frame->destroy_pending = false;
                    push(err);
                    break;
                }
                if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(NUMBER_VAL(a / b));
            break;
        }

        case OP_MODULO: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_mod", "_rmod", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (bi == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    if (ai == INT64_MIN && bi == -1) push(INT_VAL(0));
                    else push(INT_VAL(ai % bi));
                } else {
                    double bd = AS_NUMERIC(bv);
                    if (bd == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    push(NUMBER_VAL(fmod(AS_NUMERIC(av), bd)));
                }
                break;
            }
            double b = AS_NUMERIC(pop());
            double a = AS_NUMERIC(pop());
            if (b == 0) {
                Value err = OBJ_VAL(copy_string("Division by zero.", 17));
                if (vm.handler_count > 0) {
                    ExceptionHandler handler = vm.handlers[--vm.handler_count];
                    vm.stack_top = handler.saved_stack_top;
                    vm.frame_count = handler.saved_frame_count;
                    frame = &vm.frames[vm.frame_count - 1];
                    frame->ip = handler.handler_ip;
                    frame->scope_depth = handler.saved_scope_depth;
                    frame->destroy_pending = false;
                    push(err);
                    break;
                }
                if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(NUMBER_VAL(fmod(a, b)));
            break;
        }

        case OP_POWER: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_pow", "_rpow", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            double b = AS_NUMERIC(pop());
            double a = AS_NUMERIC(pop());
            push(NUMBER_VAL(pow(a, b)));
            break;
        }

        case OP_FLOOR_DIV: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_floordiv", "_rfloordiv", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if ((IS_INT(peek(0)) || IS_INT(peek(1))) && IS_NUMERIC(peek(0)) && IS_NUMERIC(peek(1))) {
                Value bv = pop();
                Value av = pop();
                int64_t ai, bi;
                if (value_to_int64_exact(av, &ai) && value_to_int64_exact(bv, &bi)) {
                    if (bi == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    if (ai == INT64_MIN && bi == -1) {
                        push(NUMBER_VAL(9223372036854775808.0));
                    } else {
                        int64_t q = ai / bi;
                        if ((ai % bi) != 0 && ((ai < 0) != (bi < 0))) q--;
                        push(INT_VAL(q));
                    }
                } else {
                    double bd = AS_NUMERIC(bv);
                    if (bd == 0) {
                        if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    push(NUMBER_VAL(floor(AS_NUMERIC(av) / bd)));
                }
                break;
            }
            double b = AS_NUMERIC(pop());
            double a = AS_NUMERIC(pop());
            if (b == 0) {
                Value err = OBJ_VAL(copy_string("Division by zero.", 17));
                if (vm.handler_count > 0) {
                    ExceptionHandler handler = vm.handlers[--vm.handler_count];
                    vm.stack_top = handler.saved_stack_top;
                    vm.frame_count = handler.saved_frame_count;
                    frame = &vm.frames[vm.frame_count - 1];
                    frame->ip = handler.handler_ip;
                    frame->scope_depth = handler.saved_scope_depth;
                    frame->destroy_pending = false;
                    push(err);
                    break;
                }
                if (raise_error(&frame, "Division by zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(NUMBER_VAL(floor(a / b)));
            break;
        }

        case OP_BIT_AND: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            if (IS_SET(peek(0)) || IS_SET(peek(1))) {
                if (!IS_SET(peek(0)) || !IS_SET(peek(1))) {
                    if (raise_error(&frame, "Both operands must be sets for set intersection.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                ObjSet* b = AS_SET(pop());
                ObjSet* a = AS_SET(pop());
                ObjSet* out = new_set();
                for (int i = 0; i < a->count; i++) {
                    if (set_contains(b, a->values[i])) set_add(out, a->values[i]);
                }
                push(OBJ_VAL(out));
                break;
            }
            { int opr = jts_try_binary_op(&frame, "_band", "_rband", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) { int64_t b = AS_INT(pop()); int64_t a = AS_INT(pop()); push(INT_VAL(a & b)); break; }
            long long b = (long long)AS_NUMERIC(pop());
            long long a = (long long)AS_NUMERIC(pop());
            push(NUMBER_VAL((double)(a & b)));
            break;
        }

        case OP_BIT_OR: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            if (IS_SET(peek(0)) || IS_SET(peek(1))) {
                if (!IS_SET(peek(0)) || !IS_SET(peek(1))) {
                    if (raise_error(&frame, "Both operands must be sets for set union.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                ObjSet* b = AS_SET(pop());
                ObjSet* a = AS_SET(pop());
                ObjSet* out = new_set();
                for (int i = 0; i < a->count; i++) set_add(out, a->values[i]);
                for (int i = 0; i < b->count; i++) set_add(out, b->values[i]);
                push(OBJ_VAL(out));
                break;
            }
            { int opr = jts_try_binary_op(&frame, "_bor", "_rbor", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) { int64_t b = AS_INT(pop()); int64_t a = AS_INT(pop()); push(INT_VAL(a | b)); break; }
            long long b = (long long)AS_NUMERIC(pop());
            long long a = (long long)AS_NUMERIC(pop());
            push(NUMBER_VAL((double)(a | b)));
            break;
        }

        case OP_BIT_XOR: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            if (IS_SET(peek(0)) || IS_SET(peek(1))) {
                if (!IS_SET(peek(0)) || !IS_SET(peek(1))) {
                    if (raise_error(&frame, "Both operands must be sets for symmetric difference.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                ObjSet* b = AS_SET(pop());
                ObjSet* a = AS_SET(pop());
                ObjSet* out = new_set();
                for (int i = 0; i < a->count; i++) {
                    if (!set_contains(b, a->values[i])) set_add(out, a->values[i]);
                }
                for (int i = 0; i < b->count; i++) {
                    if (!set_contains(a, b->values[i])) set_add(out, b->values[i]);
                }
                push(OBJ_VAL(out));
                break;
            }
            { int opr = jts_try_binary_op(&frame, "_bxor", "_rbxor", 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) { int64_t b = AS_INT(pop()); int64_t a = AS_INT(pop()); push(INT_VAL(a ^ b)); break; }
            long long b = (long long)AS_NUMERIC(pop());
            long long a = (long long)AS_NUMERIC(pop());
            push(NUMBER_VAL((double)(a ^ b)));
            break;
        }

        case OP_BIT_NOT: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_unary_op(&frame, "_bnot"); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0))) {
                if (raise_error(&frame, "Operand must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0))) { int64_t a = AS_INT(pop()); push(INT_VAL(~a)); break; }
            long long a = (long long)AS_NUMERIC(pop());
            push(NUMBER_VAL((double)(~a)));
            break;
        }

        case OP_SHIFT_LEFT: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_shl", NULL, 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) {
                int64_t b = AS_INT(pop());
                int64_t a = AS_INT(pop());
                if (b < 0 || b >= 64) {
                    if (raise_error(&frame, "Shift amount out of range.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                push(INT_VAL((int64_t)((uint64_t)a << (unsigned)b)));
                break;
            }
            long long b = (long long)AS_NUMERIC(pop());
            long long a = (long long)AS_NUMERIC(pop());
            if (b < 0 || b >= 64) {
                if (raise_error(&frame, "Shift amount out of range.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(NUMBER_VAL((double)(a << b)));
            break;
        }

        case OP_SHIFT_RIGHT: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_binary_op(&frame, "_shr", NULL, 0); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) {
                int64_t b = AS_INT(pop());
                int64_t a = AS_INT(pop());
                if (b < 0 || b >= 64) {
                    if (raise_error(&frame, "Shift amount out of range.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                push(INT_VAL(a >> b));
                break;
            }
            long long b = (long long)AS_NUMERIC(pop());
            long long a = (long long)AS_NUMERIC(pop());
            if (b < 0 || b >= 64) {
                if (raise_error(&frame, "Shift amount out of range.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(NUMBER_VAL((double)(a >> b)));
            break;
        }

        case OP_NEGATE: {
            if (frame->op_pending) { frame->op_pending = false; frame->op_pending_invert = false; break; }
            { int opr = jts_try_unary_op(&frame, "_neg"); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            if (!IS_NUMERIC(peek(0))) {
                if (raise_error(&frame, "Operand must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_INT(peek(0))) {
                int64_t a = AS_INT(pop());
                if (a == INT64_MIN) push(NUMBER_VAL(9223372036854775808.0));
                else push(INT_VAL(-a));
                break;
            }
            push(NUMBER_VAL(-AS_NUMERIC(pop())));
            break;
        }

        case OP_NOT: {
            if (frame->op_pending) {
                bool inv = frame->op_pending_invert;
                frame->op_pending = false; frame->op_pending_invert = false;
                { Value r = pop(); push(BOOL_VAL(inv ? is_falsey(r) : !is_falsey(r))); }
                break;
            }
            { int opr = jts_try_unary_op(&frame, "_not"); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            push(BOOL_VAL(is_falsey(pop())));
            break;
        }

        case OP_EQUAL: {
            if (frame->op_pending) {
                bool inv = frame->op_pending_invert;
                frame->op_pending = false; frame->op_pending_invert = false;
                { Value r = pop(); push(BOOL_VAL(inv ? is_falsey(r) : !is_falsey(r))); }
                break;
            }
            { int opr = jts_try_binary_op(&frame, "_eq", "_eq", 1); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            Value b = pop();
            Value a = pop();
            push(BOOL_VAL(values_equal(a, b)));
            break;
        }

        case OP_NOT_EQUAL: {
            if (frame->op_pending) {
                bool inv = frame->op_pending_invert;
                frame->op_pending = false; frame->op_pending_invert = false;
                { Value r = pop(); push(BOOL_VAL(inv ? is_falsey(r) : !is_falsey(r))); }
                break;
            }
            { int opr = jts_try_binary_op(&frame, "_ne", "_ne", 1); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            { int opr = jts_try_binary_op(&frame, "_eq", "_eq", 2); if (opr > 0) { break; } if (opr < 0) return INTERPRET_RUNTIME_ERROR; }
            Value b = pop();
            Value a = pop();
            push(BOOL_VAL(!values_equal(a, b)));
            break;
        }

        case OP_IS: {
            Value b = pop();
            Value a = pop();
            bool identical = false;
            if (a.type != b.type) {
                identical = false;
            } else {
                switch (a.type) {
                    case VAL_VOID:    identical = true; break;
                    case VAL_BOOL:   identical = AS_BOOL(a) == AS_BOOL(b); break;
                    case VAL_NUMBER: identical = AS_NUMERIC(a) == AS_NUMERIC(b); break;
                    case VAL_INT:    identical = AS_INT(a) == AS_INT(b); break;
                    case VAL_OBJ:    identical = AS_OBJ(a) == AS_OBJ(b); break;
                }
            }
            push(BOOL_VAL(identical));
            break;
        }

        case OP_GREATER:
        case OP_LESS:
        case OP_GREATER_EQUAL:
        case OP_LESS_EQUAL: {
            if (frame->op_pending) {
                bool inv = frame->op_pending_invert;
                frame->op_pending = false; frame->op_pending_invert = false;
                { Value r = pop(); push(BOOL_VAL(inv ? is_falsey(r) : !is_falsey(r))); }
                break;
            }
            {
                const char* lname = "_lt";
                const char* rname = "_gt";
                switch (instruction) {
                    case OP_GREATER: lname = "_gt"; rname = "_lt"; break;
                    case OP_GREATER_EQUAL: lname = "_ge"; rname = "_le"; break;
                    case OP_LESS_EQUAL: lname = "_le"; rname = "_ge"; break;
                    default: break;
                }
                int opr = jts_try_binary_op(&frame, lname, rname, 1);
                if (opr > 0) { break; }
                if (opr < 0) return INTERPRET_RUNTIME_ERROR;
            }
            if (IS_STRING(peek(0)) && IS_STRING(peek(1))) {
                ObjString* b = AS_STRING(pop());
                ObjString* a = AS_STRING(pop());
                int minlen = a->length < b->length ? a->length : b->length;
                int cmp = memcmp(a->chars, b->chars, (size_t)minlen);
                if (cmp == 0) {
                    cmp = (a->length > b->length) - (a->length < b->length);
                }
                bool result;
                switch (instruction) {
                    case OP_GREATER:      result = cmp > 0; break;
                    case OP_LESS:         result = cmp < 0; break;
                    case OP_GREATER_EQUAL: result = cmp >= 0; break;
                    default:              result = cmp <= 0; break;
                }
                push(BOOL_VAL(result));
                break;
            }
            if (IS_INT(peek(0)) && IS_INT(peek(1))) {
                int64_t b = AS_INT(pop());
                int64_t a = AS_INT(pop());
                bool result;
                switch (instruction) {
                    case OP_GREATER:      result = a > b; break;
                    case OP_LESS:         result = a < b; break;
                    case OP_GREATER_EQUAL: result = a >= b; break;
                    default:              result = a <= b; break;
                }
                push(BOOL_VAL(result));
                break;
            }
            if (!IS_NUMERIC(peek(0)) || !IS_NUMERIC(peek(1))) {
                if (raise_error(&frame, "Operands must be numbers or strings.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            double b = AS_NUMERIC(pop());
            double a = AS_NUMERIC(pop());
            bool result;
            switch (instruction) {
                case OP_GREATER:      result = a > b; break;
                case OP_LESS:         result = a < b; break;
                case OP_GREATER_EQUAL: result = a >= b; break;
                default:              result = a <= b; break;
            }
            push(BOOL_VAL(result));
            break;
        }

        case OP_OF: {
            Value container = pop();
            Value item = pop();
            bool found = false;
            if (IS_LIST(container)) {
                ObjList* list = AS_LIST(container);
                for (int i = 0; i < list->count; i++) {
                    if (values_equal(item, list->values[i])) {
                        found = true;
                        break;
                    }
                }
            } else if (IS_STRING(container)) {
                if (IS_STRING(item)) {
                    ObjString* str = AS_STRING(container);
                    ObjString* sub = AS_STRING(item);
                    if (sub->length == 0) {
                        found = true;
                    } else if (sub->length <= str->length) {
                        for (int i = 0; i <= str->length - sub->length; i++) {
                            if (memcmp(&str->chars[i], sub->chars, sub->length) == 0) {
                                found = true;
                                break;
                            }
                        }
                    }
                }
            } else if (IS_DICT(container)) {
                if (IS_STRING(item)) {
                    Value result;
                    found = dict_get(AS_DICT(container), AS_STRING(item), &result);
                }
            } else if (IS_SET(container)) {
                found = set_contains(AS_SET(container), item);
            } else {
                if (raise_error(&frame, "Right operand of 'in' must be a list, string, dict, or set.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(BOOL_VAL(found));
            break;
        }

        case OP_ASSERT: {
            Value message = pop();
            Value condition = pop();
            if (is_falsey(condition)) {
                bool caught;
                if (IS_STRING(message) && AS_STRING(message)->length > 0) {
                    caught = raise_error(&frame, "Assertion failed: %s", AS_CSTRING(message));
                } else {
                    caught = raise_error(&frame, "Assertion failed.");
                }
                if (caught) { break; }
                return INTERPRET_RUNTIME_ERROR;
            }
            break;
        }

        case OP_SAY: {
            Value value = pop();
            Value svalue;
            if (jts_instance_string_value(value, &svalue) && IS_STRING(svalue)) {
                printf("%s\n", AS_CSTRING(svalue));
            } else {
                print_value(value);
                printf("\n");
            }
            fflush(stdout);
            break;
        }

        case OP_JUMP: {
            uint16_t offset = READ_SHORT();
            frame->ip += offset;
            break;
        }

        case OP_JUMP_IF_FALSE: {
            uint16_t offset = READ_SHORT();
            if (is_falsey(peek(0))) {
                frame->ip += offset;
            }
            break;
        }

        case OP_LOOP: {
            uint16_t offset = READ_SHORT();
            frame->ip -= offset;
            break;
        }

        case OP_CALL: {
            int arg_count = READ_BYTE();
            Value callee = peek(arg_count);

            if (IS_OBJ(callee) && AS_OBJ(callee)->type == OBJ_STRING) {
                ObjString* name = AS_STRING(callee);

                if (arg_count >= 1 && IS_DICT(vm.stack_top[-arg_count])) {
                    ObjDict* receiver_dict = AS_DICT(vm.stack_top[-arg_count]);
                    Value member;
                    bool member_found = dict_get(receiver_dict, name, &member);
                    if (!member_found) {
                        Value marker;
                        if (dict_get(receiver_dict, copy_string("\x1fns", 3), &marker) &&
                            table_get(&vm.globals, name, &member)) {
                            member_found = true;
                        }
                    }
                    if (member_found) {
                        int receiver_idx = (int)(vm.stack_top - vm.stack) - arg_count;
                        int m_argc = arg_count - 1;
                        if (IS_FUNCTION(member) || IS_CLOSURE(member)) {
                            for (int i = 0; i < m_argc; i++) {
                                vm.stack[receiver_idx + i] = vm.stack[receiver_idx + 1 + i];
                            }
                            vm.stack_top--;
                            vm.stack[receiver_idx - 1] = member;
                            if (!call(member, m_argc)) {
                                if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                            }
                            frame = &vm.frames[vm.frame_count - 1];
                        } else if (IS_STRING(member)) {
                            Value result;
                            Value* m_args = &vm.stack[receiver_idx + 1];
                            if (!call_native(AS_CSTRING(member), m_argc, m_args, &result)) {
                                if (raise_error(&frame, "%s", native_last_error()[0] ? native_last_error() : "Native call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                            }
                            vm.stack_top -= arg_count + 1;
                            push(result);
                        } else if (IS_NATIVE(member)) {
                            Value result;
                            Value* m_args = &vm.stack[receiver_idx + 1];
                            if (!AS_NATIVE(member)->function(m_argc, m_args, &result)) {
                                if (raise_error(&frame, "%s", native_last_error()[0] ? native_last_error() : "Native call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                            }
                            vm.stack_top -= arg_count + 1;
                            push(result);
                        } else {
                            if (raise_error(&frame, "Namespace member '%s' is not callable.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                        }
                        break;
                    }
                }

                /* Instance methods take precedence over same-named natives
                   (e.g. a user method named "get" vs the dict get() native). */
                if (arg_count >= 1 && IS_INSTANCE(vm.stack_top[-arg_count])) {
                    ObjInstance* receiver_inst = AS_INSTANCE(vm.stack_top[-arg_count]);
                    Value method_val;
                    int vis = 0;
                    if (jts_find_method(receiver_inst->klass, name, &method_val, &vis)) {
                        if (!jts_method_accessible(receiver_inst->klass, jts_context_class(frame), vis)) {
                            if (raise_error(&frame, vis == 1 ? "Private method '%s' is not accessible here." : "Protected method '%s' is not accessible here.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                        }
                        vm.stack_top[-arg_count - 1] = method_val;
                        if (!call(method_val, arg_count)) {
                            if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                        }
                        frame = &vm.frames[vm.frame_count - 1];
                        break;
                    }
                }

                Value result;
                native_clear_last_error();
                if (call_native(name->chars, arg_count,
                                vm.stack_top - arg_count, &result)) {
                    vm.stack_top -= arg_count + 1;
                    push(result);
                    break;
                }
                if (native_exists(name->chars)) {
                    if (raise_error(&frame, "%s", native_last_error()[0] ? native_last_error() : "Native call failed.")) { break; }
                    return INTERPRET_RUNTIME_ERROR;
                }
            }

            if (IS_BOUND_METHOD(callee)) {
                ObjBoundMethod* bound = AS_BOUND_METHOD(callee);
                vm.stack_top[-arg_count - 1] = bound->receiver;
                if (!call(bound->method, arg_count)) {
                    if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                frame = &vm.frames[vm.frame_count - 1];
                break;
            }

            if (!IS_OBJ(callee) ||
                (AS_OBJ(callee)->type != OBJ_FUNCTION && AS_OBJ(callee)->type != OBJ_CLOSURE)) {
                if (raise_error(&frame, "Can only call functions.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }

            if (!call(callee, arg_count)) {
                if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            frame = &vm.frames[vm.frame_count - 1];
            break;
        }

        case OP_CLOSURE: {
            uint8_t const_idx = READ_BYTE();
            ObjFunction* function = AS_FUNCTION(frame->function->chunk.constants.values[const_idx]);
            ObjClosure* closure = new_closure(function);
            push(OBJ_VAL(closure));
            uint8_t upvalue_count = READ_BYTE();
            for (int i = 0; i < upvalue_count; i++) {
                uint8_t is_local = READ_BYTE();
                uint8_t index = READ_BYTE();
                if (is_local) {
                    closure->upvalues[i] = capture_upvalue(frame->slots + index);
                } else {
                    closure->upvalues[i] = frame->closure->upvalues[index];
                }
            }
            break;
        }

        case OP_GET_UPVALUE: {
            uint8_t slot = READ_BYTE();
            push(*frame->closure->upvalues[slot]->location);
            break;
        }

        case OP_SET_UPVALUE: {
            uint8_t slot = READ_BYTE();
            *frame->closure->upvalues[slot]->location = peek(0);
            break;
        }

        case OP_CLOSE_UPVALUE:
            close_upvalues(vm.stack_top - 1);
            pop();
            break;

        case OP_LIST: {
            int count = READ_BYTE();
            ObjList* list = new_list();
            for (int i = count - 1; i >= 0; i--) {
                list_append(list, peek(i));
            }
            vm.stack_top -= count;
            push(OBJ_VAL(list));
            break;
        }

        case OP_SET_LITERAL: {
            int count = READ_BYTE();
            ObjSet* set = new_set();
            for (int i = count - 1; i >= 0; i--) {
                set_add(set, peek(i));
            }
            vm.stack_top -= count;
            push(OBJ_VAL(set));
            break;
        }

        case OP_DICT: {
            ObjDict* dict = new_dict();
            int pair_count = (int)AS_NUMERIC(pop());
            for (int i = 0; i < pair_count; i++) {
                Value value = pop();
                ObjString* key = AS_STRING(pop());
                dict_set(dict, key, value);
            }
            push(OBJ_VAL(dict));
            break;
        }

        case OP_INDEX: {
            Value index = pop();
            Value obj = pop();
            if (IS_STRING(obj) && IS_NUMERIC(index)) {
                ObjString* str = AS_STRING(obj);
                int cp_count = jts_utf8_count(str->chars, str->length);
                int i = (int)AS_NUMERIC(index);
                if (i < 0) i += cp_count;
                if (i < 0 || i >= cp_count) {
                    if (raise_error(&frame, "String index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                int off = jts_utf8_offset(str->chars, str->length, i);
                int end_off = jts_utf8_offset(str->chars, str->length, i + 1);
                push(OBJ_VAL(copy_string(&str->chars[off], end_off - off)));
                break;
            }
            if (IS_DICT(obj)) {
                if (!IS_STRING(index)) {
                    if (raise_error(&frame, "Dict key must be a string.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                Value result;
                if (!dict_get(AS_DICT(obj), AS_STRING(index), &result)) {
                    push(VOID_VAL);
                } else {
                    push(result);
                }
                break;
            }
            if (!IS_OBJ(obj) || !IS_LIST(obj)) {
                if (raise_error(&frame, "Can only index lists.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!IS_NUMERIC(index)) {
                if (raise_error(&frame, "List index must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int i = (int)AS_NUMERIC(index);
            ObjList* list = AS_LIST(obj);
            if (i < 0) i += list->count;
            if (i < 0 || i >= list->count) {
                if (raise_error(&frame, "List index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(list_get(list, i));
            break;
        }

        case OP_INDEX_SET: {
            Value value = pop();
            Value index = pop();
            Value obj = pop();
            if (IS_DICT(obj)) {
                if (!IS_STRING(index)) {
                    if (raise_error(&frame, "Dict key must be a string.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                dict_set(AS_DICT(obj), AS_STRING(index), value);
                push(value);
                break;
            }
            if (!IS_OBJ(obj) || !IS_LIST(obj)) {
                if (raise_error(&frame, "Can only index lists and dicts.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!IS_NUMERIC(index)) {
                if (raise_error(&frame, "List index must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int i = (int)AS_NUMERIC(index);
            ObjList* list = AS_LIST(obj);
            if (i < 0) i += list->count;
            if (!list_set(list, i, value)) {
                if (raise_error(&frame, "List index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            push(value);
            break;
        }

        case OP_DEL_GLOBAL: {
            ObjString* name = READ_STRING();
            table_delete(&vm.globals, name);
            break;
        }

        case OP_DEL_INDEX: {
            Value index = pop();
            Value obj = pop();
            if (IS_DICT(obj)) {
                if (!IS_STRING(index)) {
                    if (raise_error(&frame, "Dict key must be a string.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                if (!table_delete(&AS_DICT(obj)->entries, AS_STRING(index))) {
                    if (raise_error(&frame, "Dict key not found.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                break;
            }
            if (!IS_OBJ(obj) || !IS_LIST(obj)) {
                if (raise_error(&frame, "Can only delete from lists or dicts.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!IS_NUMERIC(index)) {
                if (raise_error(&frame, "List index must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjList* list = AS_LIST(obj);
            int i = (int)AS_NUMERIC(index);
            if (i < 0) i += list->count;
            if (i < 0 || i >= list->count) {
                if (raise_error(&frame, "List index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            for (int j = i; j < list->count - 1; j++) {
                list->values[j] = list->values[j + 1];
            }
            list->count--;
            break;
        }

        case OP_SLICE: {
            Value step_v = pop();
            Value end_v = pop();
            Value start_v = pop();
            Value obj = pop();
            int len = 0;
            if (IS_STRING(obj)) {
                len = jts_utf8_count(AS_STRING(obj)->chars, AS_STRING(obj)->length);
            } else if (IS_LIST(obj)) {
                len = AS_LIST(obj)->count;
            } else {
                if (raise_error(&frame, "Can only slice strings and lists.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int step = IS_NUMERIC(step_v) ? (int)AS_NUMERIC(step_v) : 1;
            if (step == 0) {
                if (raise_error(&frame, "Slice step cannot be zero.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int start, end;
            if (step > 0) {
                start = IS_NUMERIC(start_v) ? (int)AS_NUMERIC(start_v) : 0;
                end = IS_NUMERIC(end_v) ? (int)AS_NUMERIC(end_v) : len;
                if (start < 0) start += len;
                if (end < 0) end += len;
                if (start < 0) start = 0;
                if (end > len) end = len;
            } else {
                start = IS_NUMERIC(start_v) ? (int)AS_NUMERIC(start_v) : len - 1;
                end = IS_NUMERIC(end_v) ? (int)AS_NUMERIC(end_v) : -len - 1;
                if (start < 0) start += len;
                if (end < 0) end += len;
                if (start >= len) start = len - 1;
                if (end < -1) end = -1;
            }
            if (IS_STRING(obj)) {
                ObjString* str = AS_STRING(obj);
                int cap = str->length + 1;
                char* chars = ALLOCATE(char, cap);
                int count = 0;
                for (int i = start; step > 0 ? i < end : i > end; i += step) {
                    if (i < 0 || i >= len) break;
                    int off = jts_utf8_offset(str->chars, str->length, i);
                    int eoff = jts_utf8_offset(str->chars, str->length, i + 1);
                    int clen = eoff - off;
                    memcpy(chars + count, str->chars + off, clen);
                    count += clen;
                }
                chars[count] = '\0';
                push(OBJ_VAL(take_string(chars, count)));
            } else {
                ObjList* list = AS_LIST(obj);
                ObjList* result = new_list();
                for (int i = start; step > 0 ? i < end : i > end; i += step) {
                    if (i < 0 || i >= len) break;
                    list_append(result, list->values[i]);
                }
                push(OBJ_VAL(result));
            }
            break;
        }

        case OP_LEN: {
            Value obj = pop();
            if (IS_STRING(obj)) {
                ObjString* s = AS_STRING(obj);
                push(NUMBER_VAL((double)jts_utf8_count(s->chars, s->length)));
            } else if (IS_LIST(obj)) {
                push(NUMBER_VAL((double)AS_LIST(obj)->count));
            } else if (IS_DICT(obj)) {
                push(NUMBER_VAL((double)AS_DICT(obj)->entries.live));
            } else if (IS_SET(obj)) {
                push(NUMBER_VAL((double)AS_SET(obj)->count));
            } else if (IS_TENSOR(obj)) {
                push(NUMBER_VAL((double)AS_TENSOR(obj)->size));
            } else if (IS_MATRIX(obj)) {
                push(NUMBER_VAL((double)(AS_MATRIX(obj)->rows * AS_MATRIX(obj)->cols)));
            } else {
                if (raise_error(&frame, "Cannot get length of this value.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            break;
        }

        case OP_ITER_VALUE: {
            Value index = pop();
            Value iterable = pop();
            if (!IS_NUMERIC(index)) {
                if (raise_error(&frame, "Iterator index must be a number.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int i = (int)AS_NUMERIC(index);
            if (IS_LIST(iterable)) {
                ObjList* list = AS_LIST(iterable);
                if (i < 0 || i >= list->count) {
                    if (raise_error(&frame, "List index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                push(list->values[i]);
            } else if (IS_STRING(iterable)) {
                ObjString* str = AS_STRING(iterable);
                int cp_count = jts_utf8_count(str->chars, str->length);
                if (i < 0 || i >= cp_count) {
                    if (raise_error(&frame, "String index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                int off = jts_utf8_offset(str->chars, str->length, i);
                int eoff = jts_utf8_offset(str->chars, str->length, i + 1);
                push(OBJ_VAL(copy_string(&str->chars[off], eoff - off)));
            } else if (IS_DICT(iterable)) {
                ObjDict* dict = AS_DICT(iterable);
                int found = -1;
                int idx = 0;
                for (int j = 0; j < dict->entries.capacity; j++) {
                    if (dict->entries.entries[j].key != NULL) {
                        if (idx == i) {
                            found = j;
                            break;
                        }
                        idx++;
                    }
                }
                if (found == -1) {
                    if (raise_error(&frame, "Dict index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                push(OBJ_VAL(dict->entries.entries[found].key));
            } else if (IS_SET(iterable)) {
                ObjSet* set = AS_SET(iterable);
                if (i < 0 || i >= set->count) {
                    if (raise_error(&frame, "Set index out of bounds.")) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                push(set->values[i]);
            } else {
                if (raise_error(&frame, "Cannot iterate over this value.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            break;
        }

        case OP_UNPACK: {
            int count = READ_BYTE();
            Value list_v = pop();
            if (!IS_LIST(list_v)) {
                if (raise_error(&frame, "Cannot unpack a non-list value.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjList* list = AS_LIST(list_v);
            if (list->count != count) {
                if (raise_error(&frame, "Cannot unpack %d values into %d targets.", list->count, count)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            for (int i = 0; i < count; i++) {
                push(list->values[i]);
            }
            break;
        }

        case OP_APPEND_LIST: {
            Value element = pop();
            Value list_v = peek(0);
            if (!IS_LIST(list_v)) {
                if (raise_error(&frame, "Cannot append to a non-list value.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            list_append(AS_LIST(list_v), element);
            break;
        }

        case OP_GET_ARGCOUNT: {
            push(NUMBER_VAL((double)frame->arg_count));
            break;
        }

        case OP_BREAK: {
            if (raise_error(&frame, "break reached outside of loop patching.")) { break; } return INTERPRET_RUNTIME_ERROR;
        }

        case OP_CONTINUE: {
            if (raise_error(&frame, "continue reached outside of loop patching.")) { break; } return INTERPRET_RUNTIME_ERROR;
        }

        case OP_SWAP: {
            Value a = pop();
            Value b = pop();
            push(a);
            push(b);
            break;
        }

        case OP_DEFER: {
            Value deferred = pop();
            if (frame->defer_count == frame->defer_capacity) {
                int new_capacity = frame->defer_capacity < 8 ? 8 : frame->defer_capacity * 2;
                DeferEntry* grown = (DeferEntry*)realloc(frame->defers, sizeof(DeferEntry) * (size_t)new_capacity);
                if (grown == NULL) {
                    if (raise_error(&frame, "Out of memory registering defer.")) { break; }
                    return INTERPRET_RUNTIME_ERROR;
                }
                frame->defers = grown;
                frame->defer_capacity = new_capacity;
            }
            frame->defers[frame->defer_count].closure = deferred;
            frame->defers[frame->defer_count].scope_depth = frame->scope_depth;
            frame->defer_count++;
            break;
        }

        case OP_SCOPE_ENTER: {
            frame->scope_depth++;
            break;
        }

        case OP_SCOPE_EXIT_RUN: {
            if (frame->defer_count > 0 &&
                frame->defers[frame->defer_count - 1].scope_depth == frame->scope_depth) {
                DeferEntry entry = frame->defers[--frame->defer_count];
                push(entry.closure);
                if (!call(entry.closure, 0)) {
                    if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; }
                    return INTERPRET_RUNTIME_ERROR;
                }
                vm.frames[vm.frame_count - 2].ip--;
                frame = &vm.frames[vm.frame_count - 1];
                break;
            }
            frame->scope_depth--;
            break;
        }

        case OP_DESTROY_LOCAL: {
            if (frame->destroy_pending) {
                pop(); /* destroy() result */
                pop(); /* local value */
                frame->destroy_pending = false;
                break;
            }
            {
                Value v = peek(0);
                if (IS_INSTANCE(v)) {
                    ObjInstance* inst = AS_INSTANCE(v);
                    Value method;
                    if (!inst->finalized && jts_has_destroy_method(inst, &method)) {
                        inst->finalized = true;
                        frame->destroy_pending = true;
                        frame->ip--;
                        push(method);
                        push(v);
                        if (!call(method, 1)) {
                            frame->destroy_pending = false;
                            if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; }
                            return INTERPRET_RUNTIME_ERROR;
                        }
                        frame = &vm.frames[vm.frame_count - 1];
                        break;
                    }
                }
            }
            pop();
            break;
        }

        case OP_DESTROY_SLOT: {
            uint8_t slot = READ_BYTE();
            if (frame->destroy_pending) {
                pop(); /* destroy() result */
                frame->destroy_pending = false;
                break;
            }
            {
                Value v = frame->slots[slot];
                if (IS_INSTANCE(v)) {
                    ObjInstance* inst = AS_INSTANCE(v);
                    Value method;
                    if (!inst->finalized && jts_has_destroy_method(inst, &method)) {
                        inst->finalized = true;
                        frame->destroy_pending = true;
                        frame->ip -= 2;
                        push(method);
                        push(v);
                        if (!call(method, 1)) {
                            frame->destroy_pending = false;
                            if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; }
                            return INTERPRET_RUNTIME_ERROR;
                        }
                        frame = &vm.frames[vm.frame_count - 1];
                        break;
                    }
                }
            }
            break;
        }

        case OP_NAMESPACE: {
            ObjString* name = READ_STRING();
            ObjDict* dict = new_dict();
            dict_set(dict, copy_string("\x1fns", 3), BOOL_VAL(true));
            table_set(&vm.globals, name, OBJ_VAL(dict));
            push(OBJ_VAL(dict));
            break;
        }

        case OP_NAMESPACE_SET: {
            ObjString* name = READ_STRING();
            Value value = pop();
            ObjDict* dict = AS_DICT(peek(0));
            dict_set(dict, name, value);
            pop();
            break;
        }

        case OP_CHECK_OVERRIDE: {
            ObjString* name = READ_STRING();
            ObjClass* klass = AS_CLASS(peek(0));
            bool found = false;
            for (ObjClass* k = klass->superclass; k != NULL && !found; k = k->superclass) {
                Value tmp;
                int tmp_vis;
                found = jts_find_method(k, name, &tmp, &tmp_vis);
                if (!found && name->length < 250) {
                    char buf[256];
                    buf[0] = '\x05';
                    memcpy(buf + 1, name->chars, (size_t)name->length);
                    ObjString* ak = copy_string(buf, name->length + 1);
                    found = table_get(&k->methods, ak, &tmp);
                }
            }
            if (!found) {
                if (raise_error(&frame, "Method '%s' does not override any superclass method.", name->chars)) { break; }
                return INTERPRET_RUNTIME_ERROR;
            }
            break;
        }

        case OP_MARK_ABSTRACT: {
            AS_CLASS(peek(0))->is_abstract = true;
            break;
        }

        case OP_THROW: {
            Value error = pop();
            if (vm.handler_count > 0) {
                ExceptionHandler handler = vm.handlers[--vm.handler_count];
                vm.stack_top = handler.saved_stack_top;
                vm.frame_count = handler.saved_frame_count;
                frame = &vm.frames[vm.frame_count - 1];
                frame->ip = handler.handler_ip;
                frame->scope_depth = handler.saved_scope_depth;
                frame->destroy_pending = false;
                frame->op_pending = false;
                frame->op_pending_invert = false;
                push(error);
                break;
            }
            if (IS_STRING(error)) {
                fprintf(stderr, "[line %d] Runtime Error: %s\n",
                        frame->function->chunk.lines[frame->ip - frame->function->chunk.code - 1],
                        AS_CSTRING(error));
            } else {
                fprintf(stderr, "[line %d] Runtime Error: ",
                        frame->function->chunk.lines[frame->ip - frame->function->chunk.code - 1]);
                print_value(error);
                fprintf(stderr, "\n");
            }
            return INTERPRET_RUNTIME_ERROR;
        }

        case OP_TRY_SET_IP: {
            uint16_t offset = READ_SHORT();
            if (vm.handler_count < MAX_EXCEPTION_HANDLERS) {
                ExceptionHandler* h = &vm.handlers[vm.handler_count++];
                h->handler_ip = frame->ip + offset;
                h->saved_stack_top = vm.stack_top;
                h->saved_frame_count = vm.frame_count;
                h->saved_scope_depth = frame->scope_depth;
            }
            break;
        }

        case OP_POP_TRY: {
            if (vm.handler_count > 0) {
                vm.handler_count--;
            }
            break;
        }

        case OP_CLASS: {
            ObjString* name = READ_STRING();
            ObjClass* klass = new_class(name);
            push(OBJ_VAL(klass));
            break;
        }

        case OP_INHERIT: {
            Value superclass_val = peek(0);
            Value subclass_val = peek(1);
            if (!IS_CLASS(superclass_val)) {
                if (raise_error(&frame, "Superclass must be a class.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjClass* super = AS_CLASS(superclass_val);
            ObjClass* subclass = AS_CLASS(subclass_val);
            subclass->superclass = super;
            table_add_all(&super->methods, &subclass->methods);
            pop();
            break;
        }

        case OP_METHOD: {
            ObjString* name = READ_STRING();
            Value method = peek(0);
            ObjClass* klass = AS_CLASS(peek(1));
            if (IS_CLOSURE(method)) AS_CLOSURE(method)->function->owner_class = klass;
            else if (IS_FUNCTION(method)) AS_FUNCTION(method)->owner_class = klass;
            table_set(&klass->methods, name, method);
            pop();
            break;
        }

        case OP_GET_PROPERTY: {
            ObjString* name = READ_STRING();
            Value obj = peek(0);
            if (IS_DICT(obj)) {
                ObjDict* dict = AS_DICT(obj);
                Value value;
                if (dict_get(dict, name, &value)) {
                    pop();
                    push(value);
                    break;
                }
                Value marker;
                if (dict_get(dict, copy_string("\x1fns", 3), &marker)) {
                    if (table_get(&vm.globals, name, &value)) {
                        pop();
                        push(value);
                        break;
                    }
                }
                if (raise_error(&frame, "Undefined member '%s' in namespace.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!IS_OBJ(obj)) {
                if (raise_error(&frame, "Only instances have properties.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (AS_OBJ(obj)->type == OBJ_INSTANCE) {
                ObjInstance* instance = AS_INSTANCE(obj);
                Value value;
                if (table_get(&instance->fields, name, &value)) {
                    if (jts_field_is_private(name) &&
                        !jts_same_class_family(jts_context_class(frame), instance->klass)) {
                        if (raise_error(&frame, "Private field '%s' is not accessible here.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    pop();
                    push(value);
                    break;
                }
                Value method;
                int vis = 0;
                if (jts_find_method(instance->klass, name, &method, &vis)) {
                    if (!jts_method_accessible(instance->klass, jts_context_class(frame), vis)) {
                        if (raise_error(&frame, vis == 1 ? "Private method '%s' is not accessible here." : "Protected method '%s' is not accessible here.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    ObjBoundMethod* bound = new_bound_method(obj, method);
                    pop();
                    push(OBJ_VAL(bound));
                    break;
                }
                if (raise_error(&frame, "Undefined property '%s'.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (raise_error(&frame, "Only instances have properties.")) { break; } return INTERPRET_RUNTIME_ERROR;
        }

        case OP_SET_PROPERTY: {
            ObjString* name = READ_STRING();
            Value obj = peek(1);
            if (!IS_OBJ(obj) || AS_OBJ(obj)->type != OBJ_INSTANCE) {
                if (raise_error(&frame, "Only instances have fields.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjInstance* instance = AS_INSTANCE(obj);
            if (jts_field_is_private(name) &&
                !jts_same_class_family(jts_context_class(frame), instance->klass)) {
                if (raise_error(&frame, "Private field '%s' is not accessible here.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            table_set(&instance->fields, name, peek(0));
            Value value = pop();
            pop();
            push(value);
            break;
        }

        case OP_INVOKE_WITH: {
            ObjString* method_name = READ_STRING();
            int arg_count = READ_BYTE();
            Value receiver = peek(arg_count);
            if (IS_DICT(receiver)) {
                ObjDict* dict = AS_DICT(receiver);
                Value method_val;
                bool found = dict_get(dict, method_name, &method_val);
                if (!found) {
                    Value marker;
                    if (dict_get(dict, copy_string("\x1fns", 3), &marker)) {
                        found = table_get(&vm.globals, method_name, &method_val);
                    }
                }
                if (!found) {
                    if (raise_error(&frame, "Undefined member '%s' in namespace.", method_name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                int base = (int)(vm.stack_top - vm.stack) - arg_count - 1;
                if (IS_FUNCTION(method_val) || IS_CLOSURE(method_val)) {
                    vm.stack[base] = method_val;
                    if (!call(method_val, arg_count)) {
                        if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    frame = &vm.frames[vm.frame_count - 1];
                } else if (IS_STRING(method_val)) {
                    Value result;
                    if (!call_native(AS_CSTRING(method_val), arg_count,
                                     vm.stack_top - arg_count, &result)) {
                        if (raise_error(&frame, "%s", native_last_error()[0] ? native_last_error() : "Native call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    vm.stack_top -= arg_count + 1;
                    push(result);
                } else if (IS_NATIVE(method_val)) {
                    ObjNative* nat = AS_NATIVE(method_val);
                    Value result;
                    if (!nat->function(arg_count, &vm.stack[base + 1], &result)) {
                        if (raise_error(&frame, "%s", native_last_error()[0] ? native_last_error() : "Native call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
                    }
                    vm.stack_top = &vm.stack[base];
                    push(result);
                } else {
                    if (raise_error(&frame, "Namespace member '%s' is not callable.", method_name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                break;
            }
            if (!IS_OBJ(receiver) || AS_OBJ(receiver)->type != OBJ_INSTANCE) {
                if (raise_error(&frame, "Only instances have methods.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjInstance* instance = AS_INSTANCE(receiver);
            Value method_val;
            int vis = 0;
            if (!jts_find_method(instance->klass, method_name, &method_val, &vis)) {
                if (method_name->length == 4 && memcmp(method_name->chars, "init", 4) == 0) {
                    /* No init method: construction is a no-op, receiver stays as result. */
                    vm.stack_top -= arg_count;
                    break;
                }
                if (raise_error(&frame, "Undefined method '%s'.", method_name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!jts_method_accessible(instance->klass, jts_context_class(frame), vis)) {
                if (raise_error(&frame, vis == 1 ? "Private method '%s' is not accessible here." : "Protected method '%s' is not accessible here.", method_name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            int base = (int)(vm.stack_top - vm.stack) - arg_count - 1;
            for (int i = arg_count; i >= 0; i--) {
                vm.stack[base + i + 1] = vm.stack[base + i];
            }
            vm.stack[base] = method_val;
            vm.stack_top++;
            if (!call(method_val, arg_count + 1)) {
                if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            frame = &vm.frames[vm.frame_count - 1];
            break;
        }

        case OP_NEW_INSTANCE: {
            ObjString* name = READ_STRING();
            Value klass_val;
            if (!table_get(&vm.globals, name, &klass_val)) {
                if (raise_error(&frame, "Undefined class '%s'.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!IS_CLASS(klass_val)) {
                if (raise_error(&frame, "'%s' is not a class.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            {
                ObjClass* klass = AS_CLASS(klass_val);
                if (klass->is_abstract) {
                    if (raise_error(&frame, "Cannot instantiate abstract class '%s'.", klass->name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
                }
                bool missing_abstract = false;
                const char* missing_name = NULL;
                for (int ei = 0; ei < klass->methods.capacity && !missing_abstract; ei++) {
                    ObjString* key = klass->methods.entries[ei].key;
                    if (key == NULL || key->length < 2 || key->chars[0] != '\x05') continue;
                    ObjString* plain = copy_string(key->chars + 1, key->length - 1);
                    Value tmp;
                    int tmp_vis;
                    if (!jts_find_method(klass, plain, &tmp, &tmp_vis)) {
                        missing_abstract = true;
                        missing_name = plain->chars;
                    }
                }
                if (missing_abstract) {
                    if (raise_error(&frame, "Class '%s' is abstract: it does not implement '%s'.", klass->name->chars, missing_name)) { break; } return INTERPRET_RUNTIME_ERROR;
                }
            }
            ObjInstance* instance = new_instance(AS_CLASS(klass_val));
            push(OBJ_VAL(instance));
            break;
        }

        case OP_SUPER: {
            ObjString* name = READ_STRING();
            Value receiver = peek(0);
            ObjClass* superclass = AS_CLASS(peek(1));
            Value method;
            int vis = 0;
            if (!jts_find_method(superclass, name, &method, &vis)) {
                if (raise_error(&frame, "Undefined method '%s' in superclass.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!jts_method_accessible(superclass, jts_context_class(frame), vis)) {
                if (raise_error(&frame, vis == 1 ? "Private method '%s' is not accessible here." : "Protected method '%s' is not accessible here.", name->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            ObjBoundMethod* super_bound = new_bound_method(receiver, method);
            pop();
            pop();
            push(OBJ_VAL(super_bound));
            break;
        }

        case OP_SUPER_INVOKE: {
            ObjString* method = READ_STRING();
            int arg_count = READ_BYTE();
            ObjBoundMethod* bound = AS_BOUND_METHOD(peek(arg_count));
            ObjClass* superclass = AS_CLASS(peek(arg_count + 1));
            Value method_val;
            int vis = 0;
            if (!jts_find_method(superclass, method, &method_val, &vis)) {
                if (raise_error(&frame, "Undefined method '%s' in superclass.", method->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!jts_method_accessible(superclass, jts_context_class(frame), vis)) {
                if (raise_error(&frame, vis == 1 ? "Private method '%s' is not accessible here." : "Protected method '%s' is not accessible here.", method->chars)) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            if (!call(method_val, arg_count)) {
                if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; } return INTERPRET_RUNTIME_ERROR;
            }
            frame = &vm.frames[vm.frame_count - 1];
            break;
        }

        case OP_YIELD: {
            Value yielded = pop();
            // Save generator state (IP and local variables)
            if (frame->generator != NULL) {
                ObjGenerator* gen = frame->generator;
                gen->ip = (int)(frame->ip - frame->function->chunk.code);
                int count = (int)(vm.stack_top - frame->slots);
                if (gen->saved_slot_count < count) {
                    gen->saved_slots = (Value*)reallocate(gen->saved_slots,
                        gen->saved_slot_count * sizeof(Value),
                        count * sizeof(Value));
                    gen->saved_slot_count = count;
                }
                for (int i = 0; i < count; i++) {
                    gen->saved_slots[i] = frame->slots[i];
                }
            }
            // Pop the generator frame; the caller (vm_resume_generator)
            // restores the stack to its own saved position.
            close_upvalues(frame->slots);
            vm.frame_count--;
            push(yielded);
            return INTERPRET_YIELD;
        }

        case OP_RETURN: {
            if (!frame->has_pending_return && frame->function->return_type != NULL) {
                ObjString* rann = frame->function->return_type;
                int tp = jts_type_param_index(frame->function, rann->chars);
                if (tp >= 0) {
                    const char* expected = frame->inferred_types[tp];
                    if (expected != NULL && strcmp(expected, jts_type_category(peek(0))) != 0) {
                        if (raise_error(&frame, "Generic return type mismatch: expected %s (%s) but got %s", rann->chars, expected, jts_type_category(peek(0)))) { break; }
                        return INTERPRET_RUNTIME_ERROR;
                    }
                } else if (!jts_category_matches(rann->chars, peek(0))) {
                    if (raise_error(&frame, "Return type mismatch: expected %s but got %s", rann->chars, jts_type_category(peek(0)))) { break; }
                    return INTERPRET_RUNTIME_ERROR;
                }
            }
            Value result;
            if (frame->has_pending_return) {
                pop(); /* discard finished defer's result */
                result = frame->pending_result;
            } else {
                result = pop();
                frame->pending_result = result;
                frame->has_pending_return = true;
            }
            if (frame->defer_count > 0) {
                frame->ip--;
                DeferEntry entry = frame->defers[--frame->defer_count];
                push(entry.closure);
                if (!call(entry.closure, 0)) {
                    if (raise_error(&frame, "%s", last_call_error[0] ? last_call_error : "Call failed.")) { break; }
                    return INTERPRET_RUNTIME_ERROR;
                }
                frame = &vm.frames[vm.frame_count - 1];
                break;
            }
            free(frame->defers);
            frame->defers = NULL;
            frame->defer_count = 0;
            frame->defer_capacity = 0;
            frame->has_pending_return = false;
            close_upvalues(frame->slots);
            
            // If this frame belongs to a generator, mark it as exhausted
            if (frame->generator != NULL) {
                frame->generator->exhausted = true;
                // Push the return value so vm_resume_generator can grab it,
                // and stop the VM loop to hand control back to the resumer.
                vm.frame_count--;
                push(result);
                return INTERPRET_OK;
            }
            
            vm.frame_count--;
            if (vm.callback_boundary_count > 0 &&
                vm.frame_count == vm.callback_boundaries[vm.callback_boundary_count - 1]) {
                vm.callback_boundary_count--;
                vm.callback_result = result;
                pop();
                return INTERPRET_OK;
            }
            if (vm.frame_count == 0) {
                pop();
                return INTERPRET_OK;
            }

            vm.stack_top = vm.frames[vm.frame_count].slots;
            push(result);
            frame = &vm.frames[vm.frame_count - 1];
            break;
        }

        }
    }

#undef READ_BYTE
#undef READ_SHORT
#undef READ_CONSTANT
#undef READ_STRING
#undef BINARY_OP
}

static InterpretResult run(void) {
    vm_lock();
    InterpretResult result = run_inner();
    vm_unlock();
    return result;
}

InterpretResult interpret(const char* source) {
    Chunk chunk;
    init_chunk(&chunk);

    if (!compile(source, &chunk)) {
        free_chunk(&chunk);
        return INTERPRET_COMPILE_ERROR;
    }

    chunk_store_source(&chunk, source, (int)strlen(source));

    ObjFunction* function = new_function();
    function->chunk = chunk;
    init_chunk(&chunk); /* ownership transferred to function (GC/free_vm frees it) */

    push(OBJ_VAL(function));
    call(OBJ_VAL(function), 0);

    InterpretResult result = run();

    free_chunk(&chunk); /* no-op after transfer */
    return result;
}

InterpretResult interpret_isolated(const char* source) {
    // Run a piece of source (e.g. a brought-in scroll) without continuing
    // the outer VM frames. Saves and restores the full frame stack so the
    // caller's execution resumes exactly where it left off.
    Chunk chunk;
    init_chunk(&chunk);

    if (!compile(source, &chunk)) {
        free_chunk(&chunk);
        return INTERPRET_COMPILE_ERROR;
    }

    chunk_store_source(&chunk, source, (int)strlen(source));

    ObjFunction* function = new_function();
    function->chunk = chunk;
    init_chunk(&chunk); /* ownership transferred to function (GC/free_vm frees it) */

    CallFrame saved_frames[FRAMES_MAX];
    memcpy(saved_frames, vm.frames, sizeof(vm.frames));
    int saved_frame_count = vm.frame_count;
    Value* saved_top = vm.stack_top;
    int saved_handler_count = vm.handler_count;

    vm.frame_count = 0;
    push(OBJ_VAL(function));
    call(OBJ_VAL(function), 0);

    InterpretResult result = run();

    memcpy(vm.frames, saved_frames, sizeof(vm.frames));
    vm.frame_count = saved_frame_count;
    vm.stack_top = saved_top;
    vm.handler_count = saved_handler_count;

    free_chunk(&chunk);
    return result;
}

InterpretResult vm_exec(void) {
    return run();
}

bool vm_call(Value func, int arg_count) {
    return call(func, arg_count);
}

bool vm_invoke_callback(Value func, int arg_count) {
    Value* saved_top = vm.stack_top;
    int saved_frame_count = vm.frame_count;
    int saved_boundary_count = vm.callback_boundary_count;
    if (vm.callback_boundary_count < 32) vm.callback_boundaries[vm.callback_boundary_count++] = saved_frame_count;

    push(func);
    if (!call(func, arg_count)) {
        if (last_call_error[0] != '\0') fprintf(stderr, "%s\n", last_call_error);
        vm.stack_top = saved_top;
        vm.frame_count = saved_frame_count;
        vm.callback_boundary_count = saved_boundary_count;
        return false;
    }

    InterpretResult result = run();
    vm.stack_top = saved_top;
    vm.frame_count = saved_frame_count;
    vm.callback_boundary_count = saved_boundary_count;
    return result == INTERPRET_OK;
}

bool vm_invoke_http(Value func, int arg_count, Value* out_result) {
    Value* saved_top = vm.stack_top;
    int saved_frame_count = vm.frame_count;
    int saved_boundary_count = vm.callback_boundary_count;
    if (vm.callback_boundary_count < 32) vm.callback_boundaries[vm.callback_boundary_count++] = saved_frame_count;
    vm.callback_result = VOID_VAL;

    push(func);
    if (!call(func, arg_count)) {
        if (last_call_error[0] != '\0') fprintf(stderr, "%s\n", last_call_error);
        vm.stack_top = saved_top;
        vm.frame_count = saved_frame_count;
        vm.callback_boundary_count = saved_boundary_count;
        return false;
    }

    InterpretResult result = run();
    *out_result = vm.callback_result;
    vm.stack_top = saved_top;
    vm.frame_count = saved_frame_count;
    vm.callback_boundary_count = saved_boundary_count;
    return result == INTERPRET_OK;
}

bool vm_invoke_with_args(Value func, Value* args, int arg_count, Value* out_result) {
    Value* saved_top = vm.stack_top;
    int saved_frame_count = vm.frame_count;
    int saved_boundary_count = vm.callback_boundary_count;
    if (vm.callback_boundary_count < 32) vm.callback_boundaries[vm.callback_boundary_count++] = saved_frame_count;
    vm.callback_result = VOID_VAL;

    push(func);
    for (int i = 0; i < arg_count; i++) push(args[i]);
    if (!call(func, arg_count)) {
        if (last_call_error[0] != '\0') fprintf(stderr, "%s\n", last_call_error);
        vm.stack_top = saved_top;
        vm.frame_count = saved_frame_count;
        vm.callback_boundary_count = saved_boundary_count;
        return false;
    }

    InterpretResult result = run();
    if (out_result != NULL) *out_result = vm.callback_result;
    vm.stack_top = saved_top;
    vm.frame_count = saved_frame_count;
    vm.callback_boundary_count = saved_boundary_count;
    return result == INTERPRET_OK;
}

InterpretResult vm_resume_generator(ObjGenerator* generator) {
    if (generator->exhausted) {
        push(VOID_VAL);
        return INTERPRET_OK;
    }
    
    ObjClosure* closure = generator->closure;
    ObjFunction* function = closure->function;
    int arg_count = generator->arg_count;
    
    // Save the caller's stack position so we can restore it after
    // the generator suspends or completes.
    Value* saved_top = vm.stack_top;
    int saved_frame_count = vm.frame_count;
    
    // Push the closure and arguments onto the stack
    push(OBJ_VAL(closure));
    for (int i = 0; i < arg_count; i++) {
        push(generator->args[i]);
    }
    
    // Set up frame directly, bypassing generator creation logic
    CallFrame* frame = &vm.frames[vm.frame_count++];
    frame->closure = closure;
    frame->function = function;
    frame->ip = (generator->ip > 0) ? (function->chunk.code + generator->ip) : function->chunk.code;
    frame->arg_count = arg_count;
    frame->slots = vm.stack_top - arg_count - 1;
    frame->generator = generator;
    frame->defers = NULL;
    frame->defer_count = 0;
    frame->defer_capacity = 0;
    frame->scope_depth = 0;
    frame->pending_result = VOID_VAL;
    frame->has_pending_return = false;
    frame->destroy_pending = false;
    frame->op_pending = false;
    frame->op_pending_invert = false;
    for (int gi = 0; gi < 8; gi++) frame->inferred_types[gi] = NULL;
    
    // Restore saved local variables if this is a resume
    if (generator->ip > 0 && generator->saved_slot_count > 0) {
        int count = generator->saved_slot_count;
        if (frame->slots + count >= vm.stack + STACK_MAX) {
            runtime_error("Stack overflow.");
            vm.frame_count--;
            vm.stack_top = saved_top;
            return INTERPRET_RUNTIME_ERROR;
        }
        for (int i = 0; i < count; i++) {
            frame->slots[i] = generator->saved_slots[i];
        }
        vm.stack_top = frame->slots + count;
    }
    
    InterpretResult result = run();
    
    // The generator suspended or completed. Pull the produced value off the
    // stack (if any), then restore the caller's stack state and hand the
    // value back on top.
    Value produced = VOID_VAL;
    if (result == INTERPRET_YIELD) {
        produced = pop();
    }
    vm.stack_top = saved_top;
    vm.frame_count = saved_frame_count;
    push(produced);
    return result;
}
