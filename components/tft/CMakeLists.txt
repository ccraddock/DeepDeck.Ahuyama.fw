idf_component_register(SRCS "src/tft_tasks.c" "src/tft_u8g2.c"
                    INCLUDE_DIRS "include" "${CMAKE_SOURCE_DIR}/main"
                    REQUIRES "hagl_hal" "hagl" "battery" "nvsfuncs" "oled")
