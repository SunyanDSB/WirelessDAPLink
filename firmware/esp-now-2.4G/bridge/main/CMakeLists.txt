idf_component_register(
    SRCS "app_main.c"
         "link/uart_port.c" "link/wmp.c"
         "radio/crypto.c" "radio/radio.c"
         "net/discover.c" "net/route.c" "net/pair.c" "net/liveness.c"
         "net/dap_route.c"
    INCLUDE_DIRS "."
    REQUIRES wl_protocol wl_espnow wl_config wl_ota driver
             mbedtls esp_wifi esp_event esp_netif nvs_flash esp_timer
)
