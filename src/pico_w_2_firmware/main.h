#ifndef MAIN_H
#define MAIN_H

#include "common.h"

#define ERROR_BLINK_MS 250
#define INTERFACE_CONFIG_POLL_MS 1000

typedef struct {
    float data;
    uint32_t updated_ms;
} SensorData;

void init_gpio_pins();
void core1_entry();

#endif // MAIN_H