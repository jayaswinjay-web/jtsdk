/* JTS GO seed kernel — implementation. See seed.h for the rationale. */
#include "seed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Handle table. Slot 0 is never handed out, so 0 doubles as "failure" and as
   the nil handle on the JTS GO side. */
#define SEED_MAX 65536

typedef struct {
    unsigned char* data;
    long size;
    long live;
} SeedBlock;

static SeedBlock g_slots[SEED_MAX];
static long g_next = 1;   /* slot 0 reserved */

static long seed_take(void) {
    while (g_next < SEED_MAX && g_slots[g_next].live) g_next++;
    if (g_next >= SEED_MAX) return 0;
    return g_next++;
}

static SeedBlock* seed_get(long handle) {
    if (handle <= 0 || handle >= SEED_MAX) return NULL;
    if (!g_slots[handle].live) return NULL;
    return &g_slots[handle];
}

/* ---- memory -------------------------------------------------------------- */

long seed_alloc(long bytes) {
    if (bytes < 0) return 0;
    long h = seed_take();
    if (h == 0) return 0;
    /* one extra byte so strings are always NUL-terminated */
    g_slots[h].data = (unsigned char*)calloc((size_t)bytes + 1, 1);
    if (!g_slots[h].data) { g_slots[h].live = 0; return 0; }
    g_slots[h].size = bytes;
    g_slots[h].live = 1;
    return h;
}

long seed_resize(long handle, long bytes) {
    SeedBlock* b = seed_get(handle);
    if (!b || bytes < 0) return 0;
    unsigned char* p = (unsigned char*)realloc(b->data, (size_t)bytes + 1);
    if (!p) return 0;
    if (bytes > b->size) memset(p + b->size, 0, (size_t)(bytes - b->size));
    p[bytes] = 0;
    b->data = p;
    b->size = bytes;
    return handle;
}

void seed_release(long handle) {
    SeedBlock* b = seed_get(handle);
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->size = 0;
    b->live = 0;
    if (handle < g_next) g_next = handle;
}

long seed_read8(long handle, long offset) {
    SeedBlock* b = seed_get(handle);
    if (!b || offset < 0 || offset >= b->size) return 0;
    return (long)b->data[offset];
}

void seed_write8(long handle, long offset, long byte) {
    SeedBlock* b = seed_get(handle);
    if (!b || offset < 0 || offset >= b->size) return;
    b->data[offset] = (unsigned char)(byte & 0xFF);
}

void seed_copy(long dst, long dst_off, long src, long src_off, long len) {
    SeedBlock* d = seed_get(dst);
    SeedBlock* s = seed_get(src);
    if (!d || !s || len <= 0) return;
    if (dst_off < 0 || src_off < 0) return;
    if (dst_off + len > d->size || src_off + len > s->size) return;
    memmove(d->data + dst_off, s->data + src_off, (size_t)len);
}

long seed_strlen(long handle) {
    SeedBlock* b = seed_get(handle);
    if (!b) return 0;
    return (long)strlen((const char*)b->data);
}

long seed_str_eq(long a, long b) {
    SeedBlock* x = seed_get(a);
    SeedBlock* y = seed_get(b);
    if (!x || !y) return 0;
    return strcmp((const char*)x->data, (const char*)y->data) == 0 ? 1 : 0;
}

long seed_str_cmp(long a, long b) {
    SeedBlock* x = seed_get(a);
    SeedBlock* y = seed_get(b);
    if (!x || !y) return 0;
    int r = strcmp((const char*)x->data, (const char*)y->data);
    return (long)r;
}

void seed_str_set(long handle, long offset, long byte) {
    seed_write8(handle, offset, byte);
}

/* ---- numbers ------------------------------------------------------------- */

long seed_num_to_str(double value) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%g", value);
    long len = (long)strlen(buf);
    long h = seed_alloc(len);
    SeedBlock* b = seed_get(h);
    if (b) memcpy(b->data, buf, (size_t)len);
    return h;
}

double seed_str_to_num(long handle) {
    SeedBlock* b = seed_get(handle);
    if (!b) return 0.0;
    return atof((const char*)b->data);
}

/* ---- streams ------------------------------------------------------------- */

void seed_print(long handle) {
    SeedBlock* b = seed_get(handle);
    if (!b) return;
    fwrite(b->data, 1, (size_t)b->size, stdout);
    fflush(stdout);
}

void seed_print_newline(void) {
    fputc('\n', stdout);
    fflush(stdout);
}

long seed_file_read(long path_handle) {
    SeedBlock* p = seed_get(path_handle);
    if (!p) return 0;
    FILE* f = fopen((const char*)p->data, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    long h = seed_alloc(size);
    SeedBlock* b = seed_get(h);
    if (b && size > 0) {
        size_t got = fread(b->data, 1, (size_t)size, f);
        (void)got;
    }
    fclose(f);
    return h;
}

long seed_file_write(long path_handle, long data_handle) {
    SeedBlock* p = seed_get(path_handle);
    SeedBlock* d = seed_get(data_handle);
    if (!p || !d) return 0;
    FILE* f = fopen((const char*)p->data, "wb");
    if (!f) return 0;
    if (d->size > 0) fwrite(d->data, 1, (size_t)d->size, f);
    fclose(f);
    return 1;
}

void seed_exit(long code) {
    exit((int)code);
}
