#pragma once
#include <stdint.h>
#include <stdlib.h>
#define BIT0 1u
#define BIT1 2u
#define BIT2 4u
#define BIT(n) (1u << (n))
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define portYIELD_FROM_ISR() ((void)0)
typedef uint32_t TickType_t;
typedef int BaseType_t;
static inline int xPortInIsrContext(void) { return 0; }
