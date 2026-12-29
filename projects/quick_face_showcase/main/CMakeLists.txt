idf_component_register(
    SRCS
        "main.cc"
        "assets_mmap.cc"
        "roster_app.cc"
        "roster_picker.cc"
    INCLUDE_DIRS
        "."
    REQUIRES
        efuse
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_spi
        esp_lcd
        esp_mm
        esp_partition
        esp_timer
        freertos
        nvs_flash
        spi_flash
        emote_motion
        esp_iris
        esp_mosaico_app_recovery
        espressif__esp_lcd_co5300
        espressif__esp_lcd_touch
        espressif__esp_lcd_touch_cst9220
        espressif__cjson
        lvgl__lvgl
        78__xiaozhi-fonts
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(K2D_SHOWCASE_FAULT_TEST)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE K2D_SHOWCASE_FAULT_TEST=1)
    endif()
    target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
endif()
