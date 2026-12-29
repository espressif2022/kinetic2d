#pragma once
#include "FreeRTOS.h"
typedef unsigned *SemaphoreHandle_t;
int xSemaphoreTake(SemaphoreHandle_t done, TickType_t ticks);
