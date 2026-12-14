#pragma once
#include "FreeRTOS.h"
inline SemaphoreHandle_t xSemaphoreCreateMutex(){return (void*)1;}
inline SemaphoreHandle_t xSemaphoreCreateBinary(){return (void*)1;}
inline void vSemaphoreDelete(SemaphoreHandle_t){}
inline int xSemaphoreTake(SemaphoreHandle_t,int){return pdTRUE;}
inline void xSemaphoreGive(SemaphoreHandle_t){}
