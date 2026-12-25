#pragma once
#include "FreeRTOS.h"
typedef uint32_t EventBits_t;
typedef uint32_t *EventGroupHandle_t;
static inline EventGroupHandle_t xEventGroupCreate(void) { return calloc(1,sizeof(uint32_t)); }
static inline void vEventGroupDelete(EventGroupHandle_t e) { free(e); }
static inline uint32_t xEventGroupSetBits(EventGroupHandle_t e,uint32_t b) { return e ? (*e |= b) : 0; }
static inline int xEventGroupSetBitsFromISR(EventGroupHandle_t e,uint32_t b,int *w) { (void)w; xEventGroupSetBits(e,b); return 1; }
