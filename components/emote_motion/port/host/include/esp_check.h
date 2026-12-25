#pragma once
#include "esp_err.h"
#include "esp_log.h"
#define ESP_RETURN_ON_FALSE(c,e,t,f,...) do { if (!(c)) { ESP_LOGE(t,f,##__VA_ARGS__); return (e); } } while(0)
#define ESP_RETURN_ON_ERROR(c,t,f,...) do { int _err=(c); if (_err) { ESP_LOGE(t,f,##__VA_ARGS__); return _err; } } while(0)
#define ESP_GOTO_ON_FALSE(c,e,l,t,f,...) do { if (!(c)) { ret=(e); goto l; } } while(0)
#define ESP_GOTO_ON_ERROR(c,l,t,f,...) do { ret=(c); if (ret) goto l; } while(0)
