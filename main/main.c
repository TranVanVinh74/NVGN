#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "demo_secrets.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "sdkconfig.h"
#include "telemetry.h"

#define WIFI_READY BIT0
#define SAMPLE_INTERVAL_MS 3000

static const char *TAG = "dht11_demo";
extern const uint8_t ca_pem_start[] asm("_binary_ca_pem_start");
static EventGroupHandle_t connection;
static char device_id[24];
static char boot_id[17];
static char status_topic[64];
static char online_message[48];
static char offline_message[48];

static void wifi_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(connection, WIFI_READY);
    }
    if (base == WIFI_EVENT &&
        (event == WIFI_EVENT_STA_START || event == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi connection request failed: %s", esp_err_to_name(err));
        }
    } else if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ip = data;
        ESP_LOGI(TAG, "Wi-Fi IP=" IPSTR " gateway=" IPSTR,
                 IP2STR(&ip->ip_info.ip), IP2STR(&ip->ip_info.gw));
        xEventGroupSetBits(connection, WIFI_READY);
    }
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    esp_mqtt_event_handle_t message = data;
    switch (event) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTTS connected as %s", device_id);
        if (esp_mqtt_client_enqueue(message->client, status_topic, online_message, 0, 1, 1, true) < 0) {
            ESP_LOGW(TAG, "Unable to queue retained online status");
        }
        break;
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "PUBACK msg_id=%d", message->msg_id);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT disconnected; client will reconnect");
        break;
    case MQTT_EVENT_ERROR:
        if (message->error_handle) {
            ESP_LOGW(TAG, "MQTT error type=%d tls=0x%x cert=0x%x connack=%d",
                     message->error_handle->error_type, message->error_handle->esp_tls_stack_err,
                     message->error_handle->esp_tls_cert_verify_flags,
                     message->error_handle->connect_return_code);
        }
        break;
    default:
        break;
    }
}

static void init_identity(void)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(device_id, sizeof(device_id), "dht11-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    uint8_t random_boot[8];
    esp_fill_random(random_boot, sizeof(random_boot));
    for (size_t i = 0; i < sizeof(random_boot); ++i) {
        snprintf(boot_id + i * 2, 3, "%02x", random_boot[i]);
    }
    snprintf(status_topic, sizeof(status_topic), "%s%s", DHT11_STATUS_PREFIX, device_id);
    snprintf(online_message, sizeof(online_message), "{\"online\":true,\"boot_id\":\"%s\"}", boot_id);
    snprintf(offline_message, sizeof(offline_message), "{\"online\":false,\"boot_id\":\"%s\"}", boot_id);
}

#if defined(CONFIG_SWMS_DEMO_JSON) || defined(CONFIG_SWMS_DEMO_COMPARE)
#define JSON_SAMPLE_CAPACITY 192

static int format_sample_json(char *payload, size_t capacity, const telemetry_sample_t *sample)
{
    return snprintf(payload, capacity,
                    "{\"device_id\":\"%s\",\"boot_id\":\"%s\",\"seq\":%" PRIu32
                    ",\"ts\":%" PRId64 ",\"temperature_c\":%.1f,\"humidity_pct\":%.1f}",
                    device_id, boot_id, sample->seq, sample->ts,
                    sample->reading.temperature_c, sample->reading.humidity_pct);
}
#endif

#ifdef CONFIG_SWMS_DEMO_COMPARE
static void publish_comparison_json(esp_mqtt_client_handle_t mqtt, const telemetry_sample_t *batch)
{
    char payload[DHT11_BATCH_SIZE * JSON_SAMPLE_CAPACITY + 2];
    size_t length = 0;
    for (size_t i = 0; i < DHT11_BATCH_SIZE; ++i) {
        payload[length++] = i ? ',' : '[';
        const size_t capacity = sizeof(payload) - length;
        const int written = format_sample_json(payload + length, capacity, &batch[i]);
        if (written < 0 || (size_t)written >= capacity) {
            ESP_LOGW(TAG, "Comparison JSON batch did not fit");
            return;
        }
        length += written;
    }
    payload[length++] = ']';
    const int id = esp_mqtt_client_enqueue(mqtt, DHT11_DEBUG_TOPIC, payload, length, 1, 0, true);
    if (id < 0) {
        ESP_LOGW(TAG, "MQTT outbox rejected comparison JSON: %d", id);
        return;
    }
    ESP_LOGI(TAG, "Queued comparison JSON seq=%" PRIu32 "..%" PRIu32 " payload=%u B msg_id=%d",
             batch[0].seq, batch[DHT11_BATCH_SIZE - 1].seq, (unsigned)length, id);
}
#endif

static void publish_sample(esp_mqtt_client_handle_t mqtt, const telemetry_sample_t *sample)
{
#if defined(CONFIG_SWMS_DEMO_CBOR) || defined(CONFIG_SWMS_DEMO_COMPARE)
    static telemetry_sample_t batch[DHT11_BATCH_SIZE];
    static size_t count;
    if (count < DHT11_BATCH_SIZE) {
        batch[count++] = *sample;
    }
    if (count < DHT11_BATCH_SIZE) {
        return;
    }

    uint8_t wire[DHT11_WIRE_LIMIT];
    telemetry_sizes_t sizes;
    esp_err_t err = telemetry_encode_batch(device_id, boot_id, batch, wire, &sizes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Batch encoding failed: %s", esp_err_to_name(err));
        count = 0;
        return;
    }
    const int id = esp_mqtt_client_enqueue(mqtt, DHT11_CBOR_TOPIC, (const char *)wire,
                                           sizes.wire, 1, 0, true);
    if (id >= 0) {
        ESP_LOGI(TAG, "Queued CBOR seq=%" PRIu32 "..%" PRIu32
                 " plain=%u B encoded=%u B encrypted=%u B msg_id=%d",
                 batch[0].seq, batch[count - 1].seq, (unsigned)sizes.plain,
                 (unsigned)sizes.encoded, (unsigned)sizes.wire, id);
#ifdef CONFIG_SWMS_DEMO_COMPARE
        publish_comparison_json(mqtt, batch);
#endif
        count = 0;
    }
#else
    char payload[JSON_SAMPLE_CAPACITY];
    const int length = format_sample_json(payload, sizeof(payload), sample);
    if (length < 0 || (size_t)length >= sizeof(payload)) {
        ESP_LOGW(TAG, "JSON sample did not fit");
        return;
    }
    const int id = esp_mqtt_client_enqueue(mqtt, DHT11_JSON_TOPIC, payload, length, 1, 0, true);
    if (id >= 0) {
        ESP_LOGI(TAG, "Queued JSON msg_id=%d: %s", id, payload);
    }
#endif
    if (id < 0) {
        ESP_LOGW(TAG, "MQTT outbox rejected payload: %d", id);
    }
}

void app_main(void)
{
    const char *ssid = CONFIG_SWMS_DEMO_WIFI_SSID;
    const char *password = CONFIG_SWMS_DEMO_WIFI_PASSWORD;
    const char *uri = CONFIG_SWMS_DEMO_MQTT_URI;
    wifi_config_t wifi = {0};
    const size_t ssid_length = strlen(ssid);
    const size_t password_length = strlen(password);
    if (!ssid_length || ssid_length > sizeof(wifi.sta.ssid) ||
        password_length > sizeof(wifi.sta.password) ||
        strncmp(uri, "mqtts://", 8) != 0 || !uri[8] || strpbrk(uri + 8, "@/?#")) {
        ESP_LOGE(TAG, "Set Wi-Fi and an mqtts:// broker URI in SWMS DHT11 Demo menuconfig");
        return;
    }
    memcpy(wifi.sta.ssid, ssid, ssid_length);
    memcpy(wifi.sta.password, password, password_length);

    ESP_ERROR_CHECK(dht11_init(CONFIG_SWMS_DEMO_DHT11_GPIO));
    ESP_LOGI(TAG, "DHT11 DATA on GPIO%d", CONFIG_SWMS_DEMO_DHT11_GPIO);

    connection = xEventGroupCreate();
    if (!connection) {
        ESP_LOGE(TAG, "Could not allocate connection event group");
        return;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    if (!esp_netif_create_default_wifi_sta()) {
        ESP_LOGE(TAG, "Could not create Wi-Fi interface");
        return;
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
    xEventGroupWaitBits(connection, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2, ESP_SNTP_SERVER_LIST(CONFIG_SWMS_DEMO_SNTP_SERVER, CONFIG_SWMS_DEMO_SNTP_FALLBACK));
    ESP_LOGI(TAG, "Requesting SNTP: %s, fallback %s",
             CONFIG_SWMS_DEMO_SNTP_SERVER, CONFIG_SWMS_DEMO_SNTP_FALLBACK);
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));
    while (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000)) != ESP_OK) {
        ESP_LOGW(TAG, "Waiting for SNTP before verifying TLS certificate dates");
    }
    ESP_LOGI(TAG, "SNTP synchronized, unix=%" PRId64, (int64_t)time(NULL));
    init_identity();

#if defined(CONFIG_SWMS_DEMO_CBOR) || defined(CONFIG_SWMS_DEMO_COMPARE)
    ESP_ERROR_CHECK(telemetry_init());
#endif
    const esp_mqtt_client_config_t mqtt_config = {
        .broker.address.uri = uri,
        .broker.verification.certificate = (const char *)ca_pem_start,
        .credentials.username = "device",
        .credentials.authentication.password = DEMO_MQTT_PASSWORD,
        .credentials.client_id = device_id,
        .session.keepalive = 15,
        .session.last_will = {
            .topic = status_topic,
            .msg = offline_message,
            .qos = 1,
            .retain = true,
        },
        .outbox.limit = 16384,
    };
    esp_mqtt_client_handle_t mqtt = esp_mqtt_client_init(&mqtt_config);
    if (!mqtt) {
        ESP_LOGE(TAG, "Could not create MQTT client");
        return;
    }
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_event, NULL));
    ESP_ERROR_CHECK(esp_mqtt_client_start(mqtt));

    uint32_t seq = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
        dht11_sample_t sample;
        esp_err_t err = dht11_read(&sample);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "DHT11 read failed: %s", esp_err_to_name(err));
            continue;
        }
        const telemetry_sample_t reading = {.seq = seq++, .ts = time(NULL), .reading = sample};
        publish_sample(mqtt, &reading);
    }
}
