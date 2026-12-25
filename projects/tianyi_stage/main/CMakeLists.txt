get_filename_component(TIANYI_VMD_MAIN "${CMAKE_CURRENT_LIST_DIR}/../../tianyi_vmd/main" ABSOLUTE)

idf_component_register(
    SRCS
        "main.c"
        "stage_app.c"
        "stage_preferences.c"
        "stage_fx.c"
        "stage_audio.c"
        "stage_bt.c"
        "stage_vmd.cpp"
        "${TIANYI_VMD_MAIN}/demo.c"
        "${TIANYI_VMD_MAIN}/dance_clock.cpp"
    INCLUDE_DIRS
        "."
        "${TIANYI_VMD_MAIN}"
    REQUIRES
        bt
        esp-mosaico-bsp
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_spi
        esp_lcd
        esp_mm
        esp_partition
        esp_ringbuf
        esp_timer
        freertos
        nvs_flash
        emote_motion
        esp_iris
        esp_mosaico_app_recovery
        espressif__esp_lcd_co5300
        espressif__esp_lcd_touch
        espressif__esp_lcd_touch_cst9220
        espressif__esp_mmap_assets
        lvgl__lvgl
        78__xiaozhi-fonts
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
    if(CONFIG_TIANYI_SBC_MAX_BITPOOL LESS 250 AND NOT CONFIG_BT_A2DP_USE_EXTERNAL_CODEC)
        # Compile against the same private Bluedroid types as the built-in codec.
        idf_component_get_property(bt_lib bt COMPONENT_LIB)
        target_sources(${bt_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/stage_sbc.c")
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=A2D_BldSbcInfo")
    endif()
endif()

if(CONFIG_TIANYI_HCI_DIAGNOSTICS AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE stage_hci_diagnostics.c)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_vhci_host_register_callback"
        "-Wl,--wrap=esp_vhci_host_send_packet")
endif()
