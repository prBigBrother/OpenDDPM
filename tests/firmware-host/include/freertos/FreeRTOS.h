#pragma once
#include <cassert>
#include <cstdint>
#include <cstddef>
using QueueHandle_t=void*;
using SemaphoreHandle_t=void*;
constexpr int pdTRUE=1,pdPASS=1,portMAX_DELAY=-1;
#define pdMS_TO_TICKS(ms) (ms)
