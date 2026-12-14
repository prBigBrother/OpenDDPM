#pragma once
#include "FreeRTOS.h"
void vTaskDelay(int64_t);
inline int xTaskCreate(void(*)(void*),const char*,int,void*,int,void*){return pdPASS;}
