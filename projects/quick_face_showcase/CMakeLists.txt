cmake_minimum_required(VERSION 3.16)

get_filename_component(REPO "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT DEFINED MOSAICO_VIBE_ROOT OR "${MOSAICO_VIBE_ROOT}" STREQUAL "")
    if(DEFINED ENV{MOSAICO_VIBE_ROOT} AND NOT "$ENV{MOSAICO_VIBE_ROOT}" STREQUAL "")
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
set(MOSAICO_BOOT_SPLASH_IN_BOOTLOADER OFF)

list(APPEND EXTRA_COMPONENT_DIRS
    "${REPO}/components/emote_motion"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris")

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_application.cmake")

list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components" APPEND)
idf_build_set_property(MINIMAL_BUILD ON)

project(quick_face_showcase VERSION 0.1.0)

set(ASSETS_BIN "${CMAKE_BINARY_DIR}/assets.bin")
set(PACK_ASSETS_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/scripts/pack_assets.py")
file(GLOB ROSTER_ASSET_INPUTS CONFIGURE_DEPENDS LIST_DIRECTORIES false
    "${CMAKE_CURRENT_LIST_DIR}/assets/*")
idf_component_get_property(ROSTER_FONT_DIR 78__xiaozhi-fonts COMPONENT_DIR)
set(ROSTER_FONT_FILE "${ROSTER_FONT_DIR}/cbin/font_noto_sans_common_16_4.bin")

add_custom_command(
    OUTPUT "${ASSETS_BIN}"
    COMMAND ${CMAKE_COMMAND} -E env python3 "${PACK_ASSETS_SCRIPT}"
            --project "${CMAKE_CURRENT_LIST_DIR}"
            --output "${ASSETS_BIN}"
            --partition-size 0xaf0000
            --font-file "${ROSTER_FONT_FILE}"
    DEPENDS
        "${PACK_ASSETS_SCRIPT}"
        "${CMAKE_CURRENT_LIST_DIR}/../../tools/showcase_assets.py"
        "${CMAKE_CURRENT_LIST_DIR}/../../tools/catalog_release.py"
        "${CMAKE_CURRENT_LIST_DIR}/../../tools/avatar_ems1_gate.py"
        "${CMAKE_CURRENT_LIST_DIR}/../../tools/release_io.py"
        ${ROSTER_ASSET_INPUTS}
        "${ROSTER_FONT_FILE}"
    COMMENT "Packing Quick Face portraits and CJK font into assets.bin"
)

add_custom_target(roster_assets ALL DEPENDS "${ASSETS_BIN}")
add_dependencies(app roster_assets)
esptool_py_flash_to_partition(flash "assets" "${ASSETS_BIN}")

set_property(GLOBAL APPEND PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_LABELS "assets")
set_property(GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_assets_IMAGE" "${ASSETS_BIN}")
set_property(GLOBAL PROPERTY "MOSAICO_SYSTEM_UPDATE_DATA_assets_TARGET" "roster_assets")

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/system_update.cmake")
