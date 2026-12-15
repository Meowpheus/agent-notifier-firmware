idf_component_register(SRCS "main.c" "matrix.c" "slot_layout.c" "status_line.c" "ws2812.c"
                            "ble_link.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES bt esp_driver_rmt esp_timer nvs_flash)
