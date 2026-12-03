/* tiny386's configuration of SLJIT (built with -DSLJIT_HAVE_CONFIG_PRE=1); not part of SLJIT. */
#ifndef SLJIT_CONFIG_PRE_H_
#define SLJIT_CONFIG_PRE_H_

#define SLJIT_CONFIG_AUTO 1
#define SLJIT_UTIL_STACK 0
#define SLJIT_SINGLE_THREADED 1
#define SLJIT_VERBOSE 0

#ifdef ESP_PLATFORM
/* ESP32: code and the compiler's own memory from PSRAM, cache sync by hand (esp/main/jit_mem.c) */
#include <stddef.h>
void *jit_exec_alloc(size_t size);
void jit_exec_free(void *p);
void *jit_work_alloc(size_t size);
void jit_work_free(void *p);
void jit_cache_flush(void *from, void *to);
#define SLJIT_EXECUTABLE_ALLOCATOR 0
#define SLJIT_MALLOC_EXEC(size, data) jit_exec_alloc(size)
#define SLJIT_FREE_EXEC(ptr, data) jit_exec_free(ptr)
#define SLJIT_MALLOC(size, data) jit_work_alloc(size)
#define SLJIT_FREE(ptr, data) jit_work_free(ptr)
#define SLJIT_CACHE_FLUSH(from, to) jit_cache_flush((void *) (from), (void *) (to))
#endif
#ifdef JIT_VERIFY
/* wrong arguments to the emitters fail the compilation instead of producing wrong code */
#define SLJIT_ARGUMENT_CHECKS 1
#define SLJIT_DEBUG 1
#else
#define SLJIT_DEBUG 0
#endif

#endif
