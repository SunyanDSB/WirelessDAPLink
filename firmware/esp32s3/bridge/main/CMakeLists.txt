idf_component_register(
    SRCS "app_main.c" "uart_port.c" "wmp.c"
    INCLUDE_DIRS "."
    REQUIRES wl_protocol wl_espnow wl_config wl_ota driver
)
