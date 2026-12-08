idf_component_register(
    SRCS "app_main.c"
         "store/config.c"
         "radio/crypto.c" "radio/radio.c"
         "net/pair.c" "net/link.c"
         "uart/user_uart.c"
         "led/led.c"
         "swd/swd_bitbang.c" "swd/swd_dp_ap.c" "swd/swd_console.c"
         "dap/dap_cmd.c"
    INCLUDE_DIRS "."
    REQUIRES wl_protocol wl_espnow wl_config wl_ota driver
             mbedtls esp_wifi esp_event esp_netif nvs_flash esp_timer
             esp_adc console
)
