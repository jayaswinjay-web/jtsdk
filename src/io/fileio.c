#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "io/fileio.h"
#include "core/memory.h"
#include "core/object.h"

static const uint32_t JBC_MAGIC_V1 = 0x4A545342u;
static const uint32_t JBC_MAGIC_V2 = 0x3253544Au; /* "JTS2" */
static const uint32_t JBC_MAGIC_V3 = 0x3353544Au; /* "JTS3": + generic type info on functions */

char* read_file(const char* path) {
    FILE* file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "JTS GO: Could not open file '%s'\n", path);
        exit(74);
    }

    fseek(file, 0L, SEEK_END);
    size_t file_size = ftell(file);
    rewind(file);

    char* buffer = (char*)malloc(file_size + 1);
    if (buffer == NULL) {
        fprintf(stderr, "JTS GO: Not enough memory to read '%s'\n", path);
        fclose(file);
        exit(74);
    }

    size_t bytes_read = fread(buffer, sizeof(char), file_size, file);
    if (bytes_read < file_size) {
        fprintf(stderr, "JTS GO: Could not read file '%s'\n", path);
        free(buffer);
        fclose(file);
        exit(74);
    }

    buffer[bytes_read] = '\0';
    fclose(file);
    return buffer;
}

void free_file(char* buffer) {
    free(buffer);
}

static bool write_chunk_data(FILE* file, Chunk* chunk, int version) {
    fwrite(&chunk->constants.count, sizeof(int), 1, file);
    for (int i = 0; i < chunk->constants.count; i++) {
        Value value = chunk->constants.values[i];
        if (IS_STRING(value)) {
            uint8_t kind = 3;
            ObjString* str = AS_STRING(value);
            fwrite(&kind, sizeof(uint8_t), 1, file);
            fwrite(&str->length, sizeof(int), 1, file);
            fwrite(str->chars, sizeof(char), str->length, file);
        } else if (IS_FUNCTION(value)) {
            uint8_t kind = 4;
            ObjFunction* fn = AS_FUNCTION(value);
            fwrite(&kind, sizeof(uint8_t), 1, file);
            fwrite(&fn->arity, sizeof(int), 1, file);
            fwrite(&fn->max_arity, sizeof(int), 1, file);
            fwrite(&fn->upvalue_count, sizeof(int), 1, file);
            uint8_t gen = fn->is_generator ? 1 : 0;
            fwrite(&gen, sizeof(uint8_t), 1, file);
            if (fn->name != NULL) {
                int name_len = fn->name->length;
                fwrite(&name_len, sizeof(int), 1, file);
                fwrite(fn->name->chars, sizeof(char), name_len, file);
            } else {
                int name_len = -1;
                fwrite(&name_len, sizeof(int), 1, file);
            }
            if (version >= 3) {
                fwrite(&fn->type_param_count, sizeof(int), 1, file);
                for (int ti = 0; ti < fn->type_param_count; ti++) {
                    int tl = fn->type_params[ti]->length;
                    fwrite(&tl, sizeof(int), 1, file);
                    fwrite(fn->type_params[ti]->chars, sizeof(char), tl, file);
                }
                int npt = fn->max_arity;
                fwrite(&npt, sizeof(int), 1, file);
                for (int ti = 0; ti < npt; ti++) {
                    if (ti < 16 && fn->param_types[ti] != NULL) {
                        int tl = fn->param_types[ti]->length;
                        fwrite(&tl, sizeof(int), 1, file);
                        fwrite(fn->param_types[ti]->chars, sizeof(char), tl, file);
                    } else if (ti < 16) {
                        int tl = -1;
                        fwrite(&tl, sizeof(int), 1, file);
                    } else {
                        int tl = -1;
                        fwrite(&tl, sizeof(int), 1, file);
                    }
                }
                if (fn->return_type != NULL) {
                    int rl = fn->return_type->length;
                    fwrite(&rl, sizeof(int), 1, file);
                    fwrite(fn->return_type->chars, sizeof(char), rl, file);
                } else {
                    int rl = -1;
                    fwrite(&rl, sizeof(int), 1, file);
                }
            }
            if (!write_chunk_data(file, &fn->chunk, version)) return false;
        } else if (value.type == VAL_BOOL) {
            uint8_t kind = 1;
            bool b = AS_BOOL(value);
            fwrite(&kind, sizeof(uint8_t), 1, file);
            fwrite(&b, sizeof(bool), 1, file);
        } else if (value.type == VAL_INT) {
            uint8_t kind = 5;
            int64_t n = AS_INT(value);
            fwrite(&kind, sizeof(uint8_t), 1, file);
            fwrite(&n, sizeof(int64_t), 1, file);
        } else if (value.type == VAL_NUMBER) {
            uint8_t kind = 2;
            double n = AS_NUMBER(value);
            fwrite(&kind, sizeof(uint8_t), 1, file);
            fwrite(&n, sizeof(double), 1, file);
        } else {
            uint8_t kind = 0;
            fwrite(&kind, sizeof(uint8_t), 1, file);
        }
    }
    fwrite(&chunk->count, sizeof(int), 1, file);
    if (chunk->count > 0) {
        fwrite(chunk->code, sizeof(uint8_t), chunk->count, file);
        fwrite(chunk->lines, sizeof(int), chunk->count, file);
    }
    return true;
}

bool save_bytecode(Chunk* chunk, const char* path) {
    FILE* file = fopen(path, "wb");
    if (file == NULL) {
        fprintf(stderr, "JTS GO: Could not open file '%s' for writing\n", path);
        return false;
    }

    fwrite(&JBC_MAGIC_V3, sizeof(uint32_t), 1, file);
    bool ok = write_chunk_data(file, chunk, 3);
    fclose(file);
    return ok;
}

static bool read_chunk_data(FILE* file, Chunk* chunk, int version) {
    int const_count;
    if (fread(&const_count, sizeof(int), 1, file) != 1) return false;
    if (const_count < 0 || const_count > 1000000) return false;
    for (int i = 0; i < const_count; i++) {
        uint8_t kind;
        if (fread(&kind, sizeof(uint8_t), 1, file) != 1) return false;
        switch (kind) {
            case 0: add_constant(chunk, VOID_VAL); break;
            case 1: { bool b; if (fread(&b, sizeof(bool), 1, file) != 1) return false; add_constant(chunk, BOOL_VAL(b)); break; }
            case 2: { double n; if (fread(&n, sizeof(double), 1, file) != 1) return false; add_constant(chunk, NUMBER_VAL(n)); break; }
            case 5: { int64_t n; if (fread(&n, sizeof(int64_t), 1, file) != 1) return false; add_constant(chunk, INT_VAL(n)); break; }
            case 3: {
                int len; if (fread(&len, sizeof(int), 1, file) != 1) return false;
                if (len < 0 || len > 100000000) return false;
                char* chars = ALLOCATE(char, len + 1);
                if (len > 0 && fread(chars, sizeof(char), len, file) != (size_t)len) return false;
                chars[len] = '\0';
                add_constant(chunk, OBJ_VAL(take_string(chars, len)));
                break; }
            case 4: {
                ObjFunction* fn = new_function();
                int name_len;
                uint8_t gen;
                if (fread(&fn->arity, sizeof(int), 1, file) != 1) return false;
                if (fread(&fn->max_arity, sizeof(int), 1, file) != 1) return false;
                if (fread(&fn->upvalue_count, sizeof(int), 1, file) != 1) return false;
                if (fread(&gen, sizeof(uint8_t), 1, file) != 1) return false;
                fn->is_generator = gen != 0;
                if (fread(&name_len, sizeof(int), 1, file) != 1) return false;
                if (name_len > 0) {
                    char* nm = ALLOCATE(char, name_len + 1);
                    if (fread(nm, sizeof(char), name_len, file) != (size_t)name_len) return false;
                    nm[name_len] = '\0';
                    fn->name = take_string(nm, name_len);
                } else if (name_len == 0) {
                    fn->name = copy_string("", 0);
                } else {
                    fn->name = NULL;
                }
                if (version >= 3) {
                    int tpc;
                    if (fread(&tpc, sizeof(int), 1, file) != 1) return false;
                    if (tpc < 0 || tpc > 8) return false;
                    fn->type_param_count = tpc;
                    for (int ti = 0; ti < tpc; ti++) {
                        int tl;
                        if (fread(&tl, sizeof(int), 1, file) != 1) return false;
                        if (tl < 0 || tl > 10000) return false;
                        char* tb = ALLOCATE(char, tl + 1);
                        if (tl > 0 && fread(tb, sizeof(char), tl, file) != (size_t)tl) return false;
                        tb[tl] = '\0';
                        fn->type_params[ti] = take_string(tb, tl);
                    }
                    int npt;
                    if (fread(&npt, sizeof(int), 1, file) != 1) return false;
                    if (npt < 0 || npt > 10000) return false;
                    for (int ti = 0; ti < npt; ti++) {
                        int tl;
                        if (fread(&tl, sizeof(int), 1, file) != 1) return false;
                        if (tl < -1 || tl > 10000) return false;
                        if (tl >= 0) {
                            char* tb = ALLOCATE(char, tl + 1);
                            if (tl > 0 && fread(tb, sizeof(char), tl, file) != (size_t)tl) return false;
                            tb[tl] = '\0';
                            if (ti < 16) fn->param_types[ti] = take_string(tb, tl);
                            else {
                                ObjString* tmp = take_string(tb, tl);
                                (void)tmp;
                            }
                        }
                    }
                    int rl;
                    if (fread(&rl, sizeof(int), 1, file) != 1) return false;
                    if (rl < -1 || rl > 10000) return false;
                    if (rl >= 0) {
                        char* tb = ALLOCATE(char, rl + 1);
                        if (rl > 0 && fread(tb, sizeof(char), rl, file) != (size_t)rl) return false;
                        tb[rl] = '\0';
                        fn->return_type = take_string(tb, rl);
                    }
                }
                if (!read_chunk_data(file, &fn->chunk, version)) return false;
                add_constant(chunk, OBJ_VAL(fn));
                break; }
            default: return false;
        }
    }
    int code_count;
    if (fread(&code_count, sizeof(int), 1, file) != 1) return false;
    if (code_count < 0 || code_count > 100000000) return false;
    while (chunk->capacity < code_count) {
        int old_cap = chunk->capacity;
        chunk->capacity = GROW_CAPACITY(old_cap);
        chunk->code = GROW_ARRAY(uint8_t, chunk->code, old_cap, chunk->capacity);
        chunk->lines = GROW_ARRAY(int, chunk->lines, old_cap, chunk->capacity);
        chunk->breakpoints = GROW_ARRAY(bool, chunk->breakpoints, old_cap, chunk->capacity);
        for (int j = old_cap; j < chunk->capacity; j++) chunk->breakpoints[j] = false;
    }
    chunk->count = code_count;
    if (code_count > 0) {
        if (fread(chunk->code, sizeof(uint8_t), code_count, file) != (size_t)code_count) return false;
        if (fread(chunk->lines, sizeof(int), code_count, file) != (size_t)code_count) return false;
    }
    return true;
}

bool load_bytecode_stream(FILE* file, Chunk* chunk) {
    uint32_t magic;
    if (fread(&magic, sizeof(uint32_t), 1, file) != 1) return false;
    if (magic == JBC_MAGIC_V3) {
        return read_chunk_data(file, chunk, 3);
    }
    if (magic == JBC_MAGIC_V2) {
        return read_chunk_data(file, chunk, 2);
    }
    if (magic != JBC_MAGIC_V1) {
        fprintf(stderr, "JTS GO: not a valid JTS GO bytecode file\n");
        return false;
    }

    int const_count;
    fread(&const_count, sizeof(int), 1, file);
    for (int i = 0; i < const_count; i++) {
        ValueType type;
        fread(&type, sizeof(ValueType), 1, file);
        switch (type) {
            case VAL_VOID:
                add_constant(chunk, VOID_VAL);
                break;
            case VAL_BOOL: {
                bool b;
                fread(&b, sizeof(bool), 1, file);
                add_constant(chunk, BOOL_VAL(b));
                break;
            }
            case VAL_NUMBER: {
                double n;
                fread(&n, sizeof(double), 1, file);
                add_constant(chunk, NUMBER_VAL(n));
                break;
            }
            case VAL_INT: {
                int64_t n;
                fread(&n, sizeof(int64_t), 1, file);
                add_constant(chunk, INT_VAL(n));
                break;
            }
            case VAL_OBJ: {
                int len;
                fread(&len, sizeof(int), 1, file);
                if (len > 0) {
                    char* chars = ALLOCATE(char, len + 1);
                    fread(chars, sizeof(char), len, file);
                    chars[len] = '\0';
                    ObjString* str = take_string(chars, len);
                    add_constant(chunk, OBJ_VAL(str));
                } else {
                    ObjString* str = copy_string("", 0);
                    add_constant(chunk, OBJ_VAL(str));
                }
                break;
            }
        }
    }

    int code_count;
    fread(&code_count, sizeof(int), 1, file);

    while (chunk->capacity < code_count) {
        int old_cap = chunk->capacity;
        chunk->capacity = GROW_CAPACITY(old_cap);
        chunk->code = GROW_ARRAY(uint8_t, chunk->code, old_cap, chunk->capacity);
        chunk->lines = GROW_ARRAY(int, chunk->lines, old_cap, chunk->capacity);
        chunk->breakpoints = GROW_ARRAY(bool, chunk->breakpoints, old_cap, chunk->capacity);
        for (int j = old_cap; j < chunk->capacity; j++) chunk->breakpoints[j] = false;
    }

    chunk->count = code_count;
    fread(chunk->code, sizeof(uint8_t), code_count, file);
    fread(chunk->lines, sizeof(int), code_count, file);

    return true;
}

bool load_bytecode(Chunk* chunk, const char* path) {
    FILE* file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "JTS GO: Could not open bytecode file '%s'\n", path);
        return false;
    }
    bool ok = load_bytecode_stream(file, chunk);
    fclose(file);
    return ok;
}
