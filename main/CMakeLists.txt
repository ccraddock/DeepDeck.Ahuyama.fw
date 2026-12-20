idf_component_register(SRCS  "spiffs.c" "main.c" "deepdeck_tasks.c" "keymap.c" "matrix.c" "keypress_handles.c" "gesture_handles.c" "server.c" "wifi_handles.c" "agent_mode.c" "screens_tft.c" "screens_oled.c" "wifi_link.c" "target_serial.c"
                    INCLUDE_DIRS "."
                    REQUIRES "spiffs" "mdns" "esp_http_server" "mqtt_dd" "battery" "ble" "nvsfuncs" "plugins" "rotary_encoder" "rgb_led" "menu" "bus" "apds9960" "hagl_hal" "hagl" "tft" "uuid_master" "driver") 


                    spiffs_create_partition_image(www_0 ../spiffs_image FLASH_IN_PROJECT)
