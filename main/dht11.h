#pragma once

#include "driver/gpio.h"
#include "esp_err.h"

typedef struct {
    float temperature_c;
    float humidity_pct;
} dht11_sample_t;

/** Initialize the DHT11 bus on an output-capable GPIO. */
esp_err_t dht11_init(gpio_num_t gpio);

/** Read one frame into sample. Call from one task with at least 2 s between reads. */
esp_err_t dht11_read(dht11_sample_t *sample);