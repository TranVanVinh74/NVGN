#include "dht11.h"

#include <stdint.h>

#include "driver/rmt_rx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define FRAME_BYTES 5
#define FRAME_BITS (FRAME_BYTES * 8)
#define RX_SYMBOLS 64

static gpio_num_t data_gpio;
static rmt_channel_handle_t receiver;
static QueueHandle_t rx_done;
static rmt_symbol_word_t symbols[RX_SYMBOLS];

static bool on_receive_done(rmt_channel_handle_t channel,
                            const rmt_rx_done_event_data_t *event, void *context)
{
    BaseType_t higher_priority_woken = pdFALSE;
    xQueueOverwriteFromISR((QueueHandle_t)context, &event->num_symbols, &higher_priority_woken);
    return higher_priority_woken == pdTRUE;
}

/* RMT packs two pulses per symbol. The sensor response can start in either half. */
static bool pulse_matches(size_t index, bool high, unsigned min_us, unsigned max_us)
{
    const rmt_symbol_word_t *symbol = &symbols[index / 2];
    const bool level = index % 2 ? symbol->level1 : symbol->level0;
    const unsigned duration = index % 2 ? symbol->duration1 : symbol->duration0;
    return level == high && duration >= min_us && duration <= max_us;
}

static esp_err_t decode_frame(size_t count, dht11_sample_t *sample)
{
    size_t start = 0;
    while (start + 1 < count * 2 &&
           !(pulse_matches(start, false, 60, 110) &&
             pulse_matches(start + 1, true, 60, 110))) {
        ++start;
    }
    if (start + 2 + 2 * FRAME_BITS > count * 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t bytes[FRAME_BYTES] = {0};
    for (size_t bit = 0; bit < FRAME_BITS; ++bit) {
        const size_t low = start + 2 + 2 * bit;
        if (!pulse_matches(low, false, 30, 75)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        const bool one = pulse_matches(low + 1, true, 50, 100);
        if (!one && !pulse_matches(low + 1, true, 12, 45)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        bytes[bit / 8] = (bytes[bit / 8] << 1) | one;
    }

    if ((uint8_t)(bytes[0] + bytes[1] + bytes[2] + bytes[3]) != bytes[4]) {
        return ESP_ERR_INVALID_CRC;
    }
    sample->humidity_pct = bytes[0] + bytes[1] / 10.0f;
    sample->temperature_c = bytes[2] + bytes[3] / 10.0f;
    return ESP_OK;
}

esp_err_t dht11_init(gpio_num_t gpio)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (receiver) {
        return ESP_ERR_INVALID_STATE;
    }

    rx_done = xQueueCreate(1, sizeof(size_t));
    if (!rx_done) {
        return ESP_ERR_NO_MEM;
    }
    const rmt_rx_channel_config_t config = {
        .gpio_num = gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,
        .mem_block_symbols = RX_SYMBOLS,
    };
    esp_err_t err = rmt_new_rx_channel(&config, &receiver);
    if (err != ESP_OK) {
        goto fail;
    }
    const rmt_rx_event_callbacks_t callbacks = {.on_recv_done = on_receive_done};
    err = rmt_rx_register_event_callbacks(receiver, &callbacks, rx_done);
    if (err != ESP_OK) {
        goto fail;
    }

    /* Preload the released level before enabling the open-drain output. */
    err = gpio_set_level(gpio, 1);
    if (err == ESP_OK) {
        err = gpio_set_direction(gpio, GPIO_MODE_INPUT_OUTPUT_OD);
    }
    if (err == ESP_OK) {
        err = gpio_set_pull_mode(gpio, GPIO_PULLUP_ONLY);
    }
    if (err == ESP_OK) {
        err = rmt_enable(receiver);
    }
    if (err == ESP_OK) {
        data_gpio = gpio;
        return ESP_OK;
    }

fail:
    if (receiver) {
        rmt_del_channel(receiver);
        receiver = NULL;
    }
    vQueueDelete(rx_done);
    return err;
}

esp_err_t dht11_read(dht11_sample_t *sample)
{
    if (!sample) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!receiver) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_set_level(data_gpio, 0);
    vTaskDelay(pdMS_TO_TICKS(20) + 1);

    /* Arm reception before releasing DATA so the first response edge is captured. */
    const rmt_receive_config_t config = {
        .signal_range_min_ns = 1000,
        .signal_range_max_ns = 5000000,
    };
    esp_err_t err = rmt_receive(receiver, symbols, sizeof(symbols), &config);
    gpio_set_level(data_gpio, 1);
    if (err != ESP_OK) {
        return err;
    }

    size_t count;
    if (xQueueReceive(rx_done, &count, pdMS_TO_TICKS(50) + 1) != pdTRUE) {
        err = rmt_disable(receiver);
        if (err == ESP_OK) {
            xQueueReset(rx_done);
            err = rmt_enable(receiver);
        }
        return err == ESP_OK ? ESP_ERR_TIMEOUT : err;
    }
    return decode_frame(count, sample);
}