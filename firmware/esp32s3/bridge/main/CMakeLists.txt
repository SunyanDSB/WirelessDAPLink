idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES wl_protocol wl_espnow wl_config wl_ota
)
