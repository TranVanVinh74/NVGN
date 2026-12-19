#pragma once

#include <stddef.h>
#include <stdint.h>

#include "dht11.h"

#define DHT11_BATCH_SIZE 4
#define DHT11_CBOR_LIMIT 512
#define DHT11_WIRE_LIMIT (DHT11_CBOR_LIMIT + 32)
#define DHT11_JSON_TOPIC "swms/demo/dht11"
#define DHT11_CBOR_TOPIC DHT11_JSON_TOPIC "/cbor"
#define DHT11_DEBUG_TOPIC DHT11_JSON_TOPIC "/debug"
#define DHT11_STATUS_PREFIX DHT11_JSON_TOPIC "/status/"

typedef struct {
    uint32_t seq;
    int64_t ts;
    dht11_sample_t reading;
} telemetry_sample_t;

typedef struct {
    size_t plain;
    size_t encoded;
    size_t wire;
} telemetry_sizes_t;

esp_err_t telemetry_init(void);
esp_err_t telemetry_encode_batch(const char *device_id, const char *boot_id,
                                 const telemetry_sample_t samples[DHT11_BATCH_SIZE],
                                 uint8_t wire[DHT11_WIRE_LIMIT], telemetry_sizes_t *sizes);
