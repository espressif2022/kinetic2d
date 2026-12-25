cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED MOSAICO_VIBE_ROOT)
    if(DEFINED ENV{MOSAICO_VIBE_ROOT})
        set(MOSAICO_VIBE_ROOT "$ENV{MOSAICO_VIBE_ROOT}")
    elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../submodule/esp-mosaico-utils")
        set(MOSAICO_VIBE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
    elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../esp-mosaico-vibe/submodule/esp-mosaico-utils")
        set(MOSAICO_VIBE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../esp-mosaico-vibe")
    else()
        message(FATAL_ERROR "Set MOSAICO_VIBE_ROOT (env or -DMOSAICO_VIBE_ROOT=...) to your esp-mosaico-vibe checkout")
    endif()
endif()
set(MOSAICO_UTILS_ROOT "${MOSAICO_VIBE_ROOT}/submodule/esp-mosaico-utils")
set(MOSAICO_BSP_ROOT "${MOSAICO_VIBE_ROOT}/submodule/esp-mosaico-bsp")
set(MOSAICO_ESP_IRIS_ROOT "${MOSAICO_UTILS_ROOT}/ESP-Iris")

list(APPEND EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../../components"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_ESP_IRIS_ROOT}/components/esp_iris"
)

add_compile_options(-Wno-missing-field-initializers)

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_application.cmake")
set(MOSAICO_BOOT_SPLASH_IN_BOOTLOADER OFF)
list(INSERT SDKCONFIG_DEFAULTS 0 "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.esp32s31")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components" APPEND)

idf_build_set_property(MINIMAL_BUILD ON)

set(PROJECT_VER "2.6.0")
project(xiaozhi_dafeiyu VERSION 2.6.0)

# Build the reviewed station patch from a generated copy of the pinned component.
idf_component_get_property(wifi_lib 78__esp-wifi-connect COMPONENT_LIB)
idf_component_get_property(wifi_dir 78__esp-wifi-connect COMPONENT_DIR)
set(wifi_station "${wifi_dir}/wifi_station.cc")
set(wifi_patch "${CMAKE_CURRENT_LIST_DIR}/patches/esp-wifi-connect-4.0.0-manual-ssid.patch")
set(wifi_patched "${CMAKE_CURRENT_BINARY_DIR}/wifi_station_manual_ssid.cc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wifi_station}" "${wifi_patch}")
find_program(PATCH_PROGRAM patch REQUIRED)
execute_process(
    COMMAND "${PATCH_PROGRAM}" --batch --fuzz=0 --silent
            -o "${wifi_patched}.tmp" "${wifi_station}" "${wifi_patch}"
    COMMAND_ERROR_IS_FATAL ANY
)
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${wifi_patched}.tmp" "${wifi_patched}" COMMAND_ERROR_IS_FATAL ANY)
file(REMOVE "${wifi_patched}.tmp")
get_target_property(wifi_sources ${wifi_lib} SOURCES)
list(FIND wifi_sources "${wifi_station}" wifi_station_index)
if(wifi_station_index EQUAL -1)
    message(FATAL_ERROR "Cannot identify the pinned wifi_station.cc source in 78/esp-wifi-connect")
endif()
list(REMOVE_AT wifi_sources ${wifi_station_index})
list(APPEND wifi_sources "${wifi_patched}")
set_property(TARGET ${wifi_lib} PROPERTY SOURCES "${wifi_sources}")

if(NOT PROJECT_VERSION)
    set(PROJECT_VERSION "${PROJECT_VER}")
endif()

set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_LABELS "assets")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_assets_IMAGE "${CMAKE_BINARY_DIR}/generated_assets.bin")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_assets_TARGET "generated_default_assets")
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/system_update.cmake")
