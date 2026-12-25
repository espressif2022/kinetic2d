#pragma once
#include <stdlib.h>
#define MALLOC_CAP_DEFAULT 0
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
#define MALLOC_CAP_DMA 8
static inline void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return malloc(n); }
static inline void *heap_caps_calloc(size_t n,size_t s,unsigned caps) { (void)caps; return calloc(n,s); }
#define heap_caps_free free
