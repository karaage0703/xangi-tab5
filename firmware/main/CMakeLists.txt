idf_component_register(SRCS "main.c" "font_jp.c" "tab5_keyboard.c" "tab5_network.c" "tab5_audio.c" "tab5_face.cpp"
    INCLUDE_DIRS "." REQUIRES esp_driver_i2c json esp_driver_usb_serial_jtag esp_timer esp_system microlink esp_hosted esp_wifi esp_netif nvs_flash esp_video human_face_detect)
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
