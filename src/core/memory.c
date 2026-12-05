#include "core/memory.h"
#include "core/object.h"
#include "core/table.h"
#include "../vm/vm.h"

extern VM vm;

static uint32_t bytes_allocated = 0;
static uint32_t next_gc = 1024 * 1024;

void* reallocate(void* pointer, size_t old_size, size_t new_size) {
    bytes_allocated += new_size - old_size;

    /* GC is only run at safe points in the VM loop (see vm.c), never here:
       objects under construction in C locals are not yet reachable. */

    if (new_size == 0) {
        free(pointer);
        return NULL;
    }

    void* result = realloc(pointer, new_size);
    if (result == NULL) {
        fprintf(stderr, "JTS GO: Memory allocation failed.\n");
        exit(1);
    }
    return result;
}

static void free_object(Obj* object) {
    switch (object->type) {
        case OBJ_STRING: {
            ObjString* string = (ObjString*)object;
            FREE_ARRAY(char, string->chars, string->length + 1);
            FREE_ARRAY(ObjString, object, sizeof(ObjString));
            break;
        }
        case OBJ_FUNCTION: {
            ObjFunction* function = (ObjFunction*)object;
            free_chunk(&function->chunk);
            FREE_ARRAY(ObjFunction, object, sizeof(ObjFunction));
            break;
        }
        case OBJ_CLOSURE: {
            ObjClosure* closure = (ObjClosure*)object;
            FREE_ARRAY(ObjUpvalue*, closure->upvalues, closure->upvalue_count);
            FREE_ARRAY(ObjClosure, object, sizeof(ObjClosure));
            break;
        }
        case OBJ_UPVALUE:
            FREE_ARRAY(ObjUpvalue, object, sizeof(ObjUpvalue));
            break;
        case OBJ_LIST: {
            ObjList* list = (ObjList*)object;
            FREE_ARRAY(Value, list->values, list->capacity);
            FREE_ARRAY(ObjList, object, sizeof(ObjList));
            break;
        }
        case OBJ_DICT: {
            ObjDict* dict = (ObjDict*)object;
            free_table(&dict->entries);
            FREE_ARRAY(ObjDict, object, sizeof(ObjDict));
            break;
        }
        case OBJ_SET: {
            ObjSet* set = (ObjSet*)object;
            FREE_ARRAY(Value, set->values, set->capacity);
            FREE_ARRAY(ObjSet, object, sizeof(ObjSet));
            break;
        }
        case OBJ_CLASS: {
            ObjClass* klass = (ObjClass*)object;
            free_table(&klass->methods);
            FREE_ARRAY(ObjClass, object, sizeof(ObjClass));
            break;
        }
        case OBJ_INSTANCE: {
            ObjInstance* instance = (ObjInstance*)object;
            free_table(&instance->fields);
            FREE_ARRAY(ObjInstance, object, sizeof(ObjInstance));
            break;
        }
        case OBJ_BOUND_METHOD:
            FREE_ARRAY(ObjBoundMethod, object, sizeof(ObjBoundMethod));
            break;
        case OBJ_NATIVE:
            FREE_ARRAY(ObjNative, object, sizeof(ObjNative));
            break;
        case OBJ_HTTP_SERVER:
            FREE_ARRAY(ObjHttpServer, object, sizeof(ObjHttpServer));
            break;
        case OBJ_TENSOR: {
            ObjTensor* tensor = (ObjTensor*)object;
            if (tensor->data) FREE_ARRAY(double, tensor->data, tensor->size);
            if (tensor->shape) FREE_ARRAY(int, tensor->shape, tensor->ndim);
            FREE_ARRAY(ObjTensor, object, sizeof(ObjTensor));
            break;
        }
        case OBJ_MATRIX: {
            ObjMatrix* matrix = (ObjMatrix*)object;
            for (int i = 0; i < matrix->rows; i++) {
                FREE_ARRAY(double, matrix->data[i], matrix->cols);
            }
            FREE_ARRAY(double*, matrix->data, matrix->rows);
            FREE_ARRAY(ObjMatrix, object, sizeof(ObjMatrix));
            break;
        }
        case OBJ_GENERATOR: {
            ObjGenerator* generator = (ObjGenerator*)object;
            if (generator->args) FREE_ARRAY(Value, generator->args, generator->arg_count);
            if (generator->saved_slots) FREE_ARRAY(Value, generator->saved_slots, generator->saved_slot_count);
            FREE_ARRAY(ObjGenerator, object, sizeof(ObjGenerator));
            break;
        }
    }
}

bool jts_memory_pressure(void) {
    return bytes_allocated > next_gc;
}

static Obj** gray_stack = NULL;
static int gray_count = 0;
static int gray_capacity = 0;

static void gray_push(Obj* obj) {
    if (obj == NULL || obj->marked) return;
    obj->marked = true;
    if (gray_count == gray_capacity) {
        gray_capacity = gray_capacity < 64 ? 64 : gray_capacity * 2;
        gray_stack = (Obj**)realloc(gray_stack, sizeof(Obj*) * (size_t)gray_capacity);
        if (gray_stack == NULL) {
            fprintf(stderr, "JTS GO: Memory allocation failed.\n");
            exit(1);
        }
    }
    gray_stack[gray_count++] = obj;
}

static void mark_value(Value value) {
    if (IS_OBJ(value)) gray_push(AS_OBJ(value));
}

void jts_gc_mark_value(Value value) {
    mark_value(value);
}

static void mark_table(Table* table) {
    if (table == NULL || table->entries == NULL) return;
    for (int i = 0; i < table->capacity; i++) {
        if (table->entries[i].key != NULL) {
            gray_push((Obj*)table->entries[i].key);
            mark_value(table->entries[i].value);
        }
    }
}

static void mark_chunk_constants(Chunk* chunk) {
    for (int i = 0; i < chunk->constants.count; i++) {
        mark_value(chunk->constants.values[i]);
    }
}

static bool gc_in_progress = false;

void collect_garbage(void) {
    if (gc_in_progress) return;
    gc_in_progress = true;
    gray_count = 0;

    /* Roots: value stack (extended to the highest handler-saved top),
       global/scroll tables, call frames, open upvalues, callback result. */
    Value* top = vm.stack_top;
    for (int i = 0; i < vm.handler_count; i++) {
        if (vm.handlers[i].saved_stack_top > top) top = vm.handlers[i].saved_stack_top;
    }
    for (Value* slot = vm.stack; slot < top; slot++) mark_value(*slot);
    mark_table(&vm.globals);
    mark_table(&vm.strings);
    mark_table(&vm.scrolls_loaded);
    for (int i = 0; i < vm.frame_count; i++) {
        if (vm.frames[i].closure != NULL) gray_push((Obj*)vm.frames[i].closure);
        if (vm.frames[i].function != NULL) gray_push((Obj*)vm.frames[i].function);
        if (vm.frames[i].generator != NULL) gray_push((Obj*)vm.frames[i].generator);
        for (int d = 0; d < vm.frames[i].defer_count; d++) mark_value(vm.frames[i].defers[d].closure);
        if (vm.frames[i].has_pending_return) mark_value(vm.frames[i].pending_result);
    }
    for (ObjUpvalue* upv = vm.open_upvalues; upv != NULL; upv = upv->next) {
        gray_push((Obj*)upv);
    }
    mark_value(vm.callback_result);
    jts_gc_mark_extra();

    /* Trace reachable objects. */
    while (gray_count > 0) {
        Obj* obj = gray_stack[--gray_count];
        switch (obj->type) {
            case OBJ_STRING:
            case OBJ_NATIVE:
            case OBJ_TENSOR:
            case OBJ_MATRIX:
                break;
            case OBJ_FUNCTION: {
                ObjFunction* fn = (ObjFunction*)obj;
                if (fn->name != NULL) gray_push((Obj*)fn->name);
                if (fn->owner_class != NULL) gray_push((Obj*)fn->owner_class);
                for (int ti = 0; ti < fn->type_param_count; ti++) gray_push((Obj*)fn->type_params[ti]);
                for (int ti = 0; ti < 16; ti++) if (fn->param_types[ti] != NULL) gray_push((Obj*)fn->param_types[ti]);
                if (fn->return_type != NULL) gray_push((Obj*)fn->return_type);
                mark_chunk_constants(&fn->chunk);
                break;
            }
            case OBJ_CLOSURE: {
                ObjClosure* cl = (ObjClosure*)obj;
                gray_push((Obj*)cl->function);
                for (int i = 0; i < cl->upvalue_count; i++) {
                    if (cl->upvalues[i] != NULL) gray_push((Obj*)cl->upvalues[i]);
                }
                break;
            }
            case OBJ_UPVALUE: {
                ObjUpvalue* upv = (ObjUpvalue*)obj;
                mark_value(upv->closed);
                if (upv->location == &upv->closed) {
                    /* already marked via closed */
                } else if (upv->location >= vm.stack && upv->location < vm.stack + STACK_MAX) {
                    mark_value(*upv->location);
                }
                break;
            }
            case OBJ_LIST: {
                ObjList* list = (ObjList*)obj;
                for (int i = 0; i < list->count; i++) mark_value(list->values[i]);
                break;
            }
            case OBJ_DICT: mark_table(&((ObjDict*)obj)->entries); break;
            case OBJ_SET: {
                ObjSet* set = (ObjSet*)obj;
                for (int i = 0; i < set->count; i++) mark_value(set->values[i]);
                break;
            }
            case OBJ_CLASS: {
                ObjClass* klass = (ObjClass*)obj;
                if (klass->name != NULL) gray_push((Obj*)klass->name);
                if (klass->superclass != NULL) gray_push((Obj*)klass->superclass);
                mark_table(&klass->methods);
                break;
            }
            case OBJ_INSTANCE: {
                ObjInstance* inst = (ObjInstance*)obj;
                if (inst->klass != NULL) gray_push((Obj*)inst->klass);
                mark_table(&inst->fields);
                break;
            }
            case OBJ_BOUND_METHOD: {
                ObjBoundMethod* bound = (ObjBoundMethod*)obj;
                mark_value(bound->receiver);
                mark_value(bound->method);
                break;
            }
            case OBJ_HTTP_SERVER: {
                ObjHttpServer* server = (ObjHttpServer*)obj;
                mark_value(server->handler);
                for (int i = 0; i < server->route_count; i++) mark_value(server->routes[i].body);
                break;
            }
            case OBJ_GENERATOR: {
                ObjGenerator* gen = (ObjGenerator*)obj;
                if (gen->closure != NULL) gray_push((Obj*)gen->closure);
                for (int i = 0; gen->args != NULL && i < gen->arg_count; i++) mark_value(gen->args[i]);
                for (int i = 0; gen->saved_slots != NULL && i < gen->saved_slot_count; i++) mark_value(gen->saved_slots[i]);
                if (gen->slots != NULL && gen->slot_count > 0 &&
                    !(gen->slots >= vm.stack && gen->slots < vm.stack + STACK_MAX)) {
                    for (int i = 0; i < gen->slot_count; i++) mark_value(gen->slots[i]);
                }
                break;
            }
        }
    }
    free(gray_stack);
    gray_stack = NULL;
    gray_capacity = 0;
    gray_count = 0;

    /* Sweep: free unmarked objects, unmark survivors. */
    Obj** link = &objects;
    while (*link != NULL) {
        Obj* obj = *link;
        if (!obj->marked) {
            *link = obj->next;
            jts_call_destroy_if_needed(obj);
            free_object(obj);
        } else {
            obj->marked = false;
            link = &obj->next;
        }
    }

    next_gc = bytes_allocated * 2 + 1024 * 1024;
    if (next_gc < bytes_allocated) next_gc = bytes_allocated + 1024 * 1024;
    gc_in_progress = false;
}

void free_objects(void) {
    /* Run destroy() finalizers for live instances before freeing. */
    gc_in_progress = true;
    for (Obj* obj = objects; obj != NULL; obj = obj->next) {
        jts_call_destroy_if_needed(obj);
    }
    gc_in_progress = false;
    /* The live object list is the `objects` head in object.c (all
       allocations link there); vm.objects is not the allocation list. */
    Obj* object = objects;
    while (object != NULL) {
        Obj* next = object->next;
        free_object(object);
        object = next;
    }
    objects = NULL;
}
