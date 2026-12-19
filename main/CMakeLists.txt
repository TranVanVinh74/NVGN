set(secret_dir "${CMAKE_CURRENT_SOURCE_DIR}/../.demo-secrets")
if(NOT EXISTS "${secret_dir}/ca.pem" OR NOT EXISTS "${secret_dir}/device/demo_secrets.h")
    message(FATAL_ERROR "Run tools/provision_demo.py to create the local MQTT CA and credentials.")
endif()

idf_component_register(SRCS "main.c" "dht11.c" "telemetry.c"
    PRIV_INCLUDE_DIRS "${secret_dir}/device"
    PRIV_REQUIRES esp_driver_gpio esp_driver_rmt esp_event esp_hw_support esp_netif esp_wifi
                  espressif__cbor espressif__mqtt laride__heatshrink mbedtls)
target_add_binary_data(${COMPONENT_LIB} "${secret_dir}/ca.pem" TEXT)
