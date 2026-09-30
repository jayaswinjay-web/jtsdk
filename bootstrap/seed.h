/* JTS GO seed kernel — the only C in the self-hosted toolchain.
 *
 * Everything above this file is JTS GO. The compiler and the runtime are both
 * written in JTS GO; this kernel exists only because a language needs *some*
 * way to reach memory, the terminal and the filesystem. It deliberately
 * exposes raw, unopinionated primitives — no values, no types, no policy.
 *
 * Primitives fall into three groups:
 *   memory   alloc/resize/release/copy/fill/compare
 *   numbers  double<->string (the only place formatting is allowed to exist)
 *   streams  stdout write, file open/read/write/close
 *
 * A "handle" is an integer index into a table of live allocations. The
 * JTS GO side never sees a raw pointer, so it cannot corrupt the heap.
 */
#ifndef JTS_SEED_H
#define JTS_SEED_H

#include <stddef.h>

/* ---- memory -------------------------------------------------------------- */
long seed_alloc(long bytes);          /* returns handle, 0 on failure       */
long seed_resize(long handle, long bytes);
void seed_release(long handle);
long seed_read8(long handle, long offset);
void seed_write8(long handle, long offset, long byte);
void seed_copy(long dst, long dst_off, long src, long src_off, long len);
long seed_strlen(long handle);
long seed_str_eq(long a, long b);      /* 1 if equal, 0 otherwise            */
long seed_str_cmp(long a, long b);     /* <0, 0, >0 as strcmp                */
void seed_str_set(long handle, long offset, long byte);

/* ---- numbers ------------------------------------------------------------- */
long seed_num_to_str(double value);   /* handle to a NUL-terminated string  */
double seed_str_to_num(long handle);

/* ---- streams ------------------------------------------------------------- */
void seed_print(long handle);          /* write string to stdout, no newline  */
void seed_print_newline(void);
long seed_file_read(long path_handle); /* whole file, returns handle or 0    */
long seed_file_write(long path_handle, long data_handle);
void seed_exit(long code);

#endif /* JTS_SEED_H */
