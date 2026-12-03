// Memory for the JIT (USE_FAST=jit, ../../fast/fast_jit.h) on ESP32-P4.
//
// Code lives in PSRAM: the internal heap is not executable with memory
// protection on, PSRAM is (chip revisions below v3 have no PMP entry for it).
// After code is written its lines are written back from the data cache and
// dropped from the instruction caches of both cores.
#ifdef FAST_JIT
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "rom/cache.h"

#define JIT_LINE 128   // the largest cache line (L1 64 bytes, L2 128)

void *jit_exec_alloc(size_t size)
{
	size = (size + JIT_LINE - 1) & ~(size_t) (JIT_LINE - 1);
	return heap_caps_aligned_alloc(JIT_LINE, size, MALLOC_CAP_SPIRAM);
}

void jit_exec_free(void *p)
{
	heap_caps_free(p);
}

void *jit_work_alloc(size_t size)
{
	return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

void jit_work_free(void *p)
{
	heap_caps_free(p);
}

void jit_cache_flush(void *from, void *to)
{
	static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
	const uintptr_t a = (uintptr_t) from & ~(uintptr_t) (JIT_LINE - 1);
	const uintptr_t e = ((uintptr_t) to + JIT_LINE - 1) & ~(uintptr_t) (JIT_LINE - 1);
	const esp_err_t err = esp_cache_msync((void *) a, e - a, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
	portENTER_CRITICAL(&lock);
	const int bad = Cache_Invalidate_Addr(CACHE_MAP_L1_ICACHE_MASK, a, e - a);
	portEXIT_CRITICAL(&lock);
	if (err != ESP_OK || bad) {   // the code there must not run
		printf("jit: cache sync of %p..%p failed (msync %s, invalidate %d)\n", (void *) a, (void *) e, esp_err_to_name(err), bad);
		abort();
	}
}
#endif
