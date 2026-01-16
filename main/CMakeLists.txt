idf_component_register(
    SRCS "aura_firmware.c"
    INCLUDE_DIRS "."
    REQUIRES espressif__esp-sr espressif__esp-dsp esp_wifi nvs_flash esp_event esp_netif esp_websocket_client
)
