#include "telemetry.h"

#include <string.h>

#include "cbor.h"
#include "demo_secrets.h"
#include "heatshrink_encoder.h"
#include "psa/crypto.h"

#define HEATSHRINK_WINDOW_BITS 8
#define HEATSHRINK_LOOKAHEAD_BITS 4
#define HEADER_SIZE 4
#define NONCE_SIZE 12

static mbedtls_svc_key_id_t key;
static uint8_t plain[DHT11_CBOR_LIMIT];
static uint8_t compressed[DHT11_CBOR_LIMIT];

esp_err_t telemetry_init(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, 128);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attributes, PSA_ALG_GCM);
    const psa_status_t result = psa_import_key(&attributes, DEMO_PAYLOAD_KEY,
                                               sizeof(DEMO_PAYLOAD_KEY), &key);
    psa_reset_key_attributes(&attributes);
    return result == PSA_SUCCESS ? ESP_OK : ESP_FAIL;
}

static CborError encode_sample(CborEncoder *array, const char *device_id, const char *boot_id,
                               const telemetry_sample_t *sample)
{
    CborEncoder fields;
    if (cbor_encoder_create_map(array, &fields, 6) != CborNoError ||
        cbor_encode_text_stringz(&fields, "device_id") != CborNoError ||
        cbor_encode_text_stringz(&fields, device_id) != CborNoError ||
        cbor_encode_text_stringz(&fields, "boot_id") != CborNoError ||
        cbor_encode_text_stringz(&fields, boot_id) != CborNoError ||
        cbor_encode_text_stringz(&fields, "seq") != CborNoError ||
        cbor_encode_uint(&fields, sample->seq) != CborNoError ||
        cbor_encode_text_stringz(&fields, "ts") != CborNoError ||
        cbor_encode_int(&fields, sample->ts) != CborNoError ||
        cbor_encode_text_stringz(&fields, "temperature_c") != CborNoError ||
        cbor_encode_float(&fields, sample->reading.temperature_c) != CborNoError ||
        cbor_encode_text_stringz(&fields, "humidity_pct") != CborNoError ||
        cbor_encode_float(&fields, sample->reading.humidity_pct) != CborNoError) {
        return CborErrorOutOfMemory;
    }
    return cbor_encoder_close_container(array, &fields);
}

static size_t compress_batch(size_t length)
{
    heatshrink_encoder *encoder = heatshrink_encoder_alloc(HEATSHRINK_WINDOW_BITS,
                                                           HEATSHRINK_LOOKAHEAD_BITS);
    if (!encoder) {
        return 0;
    }

    size_t consumed = 0;
    size_t total = 0;
    size_t result = 0;
    HSE_finish_res finish = HSER_FINISH_MORE;
    do {
        if (consumed < length) {
            size_t accepted;
            if (heatshrink_encoder_sink(encoder, &plain[consumed], length - consumed,
                                        &accepted) != HSER_SINK_OK) {
                break;
            }
            consumed += accepted;
        }
        if (consumed == length) {
            finish = heatshrink_encoder_finish(encoder);
            if (finish < 0) {
                break;
            }
        }

        HSE_poll_res poll;
        do {
            size_t written;
            poll = heatshrink_encoder_poll(encoder, &compressed[total], length - total, &written);
            total += written;
        } while (poll == HSER_POLL_MORE && total < length);
        if (poll < 0 || total >= length) {
            break;
        }
        if (finish == HSER_FINISH_DONE) {
            result = total;
            break;
        }
    } while (true);

    heatshrink_encoder_free(encoder);
    return result;
}

esp_err_t telemetry_encode_batch(const char *device_id, const char *boot_id,
                                 const telemetry_sample_t samples[DHT11_BATCH_SIZE],
                                 uint8_t wire[DHT11_WIRE_LIMIT], telemetry_sizes_t *sizes)
{
    CborEncoder encoder;
    CborEncoder array;
    cbor_encoder_init(&encoder, plain, sizeof(plain), 0);
    if (cbor_encoder_create_array(&encoder, &array, DHT11_BATCH_SIZE) != CborNoError) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (size_t i = 0; i < DHT11_BATCH_SIZE; ++i) {
        if (encode_sample(&array, device_id, boot_id, &samples[i]) != CborNoError) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    if (cbor_encoder_close_container(&encoder, &array) != CborNoError) {
        return ESP_ERR_INVALID_SIZE;
    }
    const size_t plain_length = cbor_encoder_get_buffer_size(&encoder, plain);
    const size_t compressed_length = compress_batch(plain_length);
    const bool use_compression = compressed_length != 0;
    const uint8_t *data = use_compression ? compressed : plain;
    const size_t data_length = use_compression ? compressed_length : plain_length;

    /* Version, compression flag and decoded length are authenticated by GCM. */
    wire[0] = 1;
    wire[1] = use_compression;
    wire[2] = plain_length >> 8;
    wire[3] = plain_length & 0xff;
    if (psa_generate_random(wire + HEADER_SIZE, NONCE_SIZE) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    size_t encrypted_length;
    const size_t prefix = HEADER_SIZE + NONCE_SIZE;
    if (psa_aead_encrypt(key, PSA_ALG_GCM, wire + HEADER_SIZE, NONCE_SIZE,
                         wire, HEADER_SIZE, data, data_length, wire + prefix,
                         DHT11_WIRE_LIMIT - prefix, &encrypted_length) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    *sizes = (telemetry_sizes_t){plain_length, data_length, prefix + encrypted_length};
    return ESP_OK;
}
