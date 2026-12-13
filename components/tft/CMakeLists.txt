idf_component_register(SRCS "src/tft_tasks.c" "src/tft_u8g2.c" "src/tft_demo.c" "src/ui.c" "src/ui_fonts.c"
                    INCLUDE_DIRS "include" "${CMAKE_SOURCE_DIR}/main"
                    REQUIRES "hagl_hal" "hagl" "battery" "nvsfuncs" "oled" "esp_timer"
                    EMBED_FILES "images/sunset.rgb565" "images/swirl.rgb565" "images/testcard.rgb565")
