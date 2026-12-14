#pragma once
#include "FreeRTOS.h"
inline QueueHandle_t xQueueCreate(int,size_t){return (void*)1;}
int xQueueSend(QueueHandle_t,const void*,int);
inline int xQueueReceive(QueueHandle_t,void*,int){return 0;}
inline void xQueueOverwrite(QueueHandle_t,const void*){}
