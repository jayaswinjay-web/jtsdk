#ifndef jts_gui_h
#define jts_gui_h

#include "common.h"
#include "core/value.h"
#include "vm/vm.h"

void register_gui_natives(void);
bool call_gui_native(const char* name, int arg_count, Value* args, Value* result);

#endif
