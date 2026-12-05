#ifndef jts_native_h
#define jts_native_h

#include "common.h"
#include "core/value.h"
#include "vm/vm.h"

void register_native_functions(void);
bool call_native(const char* name, int arg_count, Value* args, Value* result);
bool native_exists(const char* name);
const char* native_last_error(void);
void native_clear_last_error(void);
void native_set_last_error(const char* format, ...);
bool call_gui_native(const char* name, int arg_count, Value* args, Value* result);
void set_program_args(int argc, const char** argv);

#endif
