get_filename_component(STAGE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." REALPATH)
get_filename_component(REPO "${STAGE_DIR}/../.." ABSOLUTE)
if(NOT DEFINED MOSAICO_VIBE_ROOT OR "${MOSAICO_VIBE_ROOT}" STREQUAL "")
    if(DEFINED ENV{MOSAICO_VIBE_ROOT} AND NOT "$ENV{MOSAICO_VIBE_ROOT}" STREQUAL "")
        set(MOSAICO_VIBE_ROOT "$ENV{MOSAICO_VIBE_ROOT}")
    elseif(EXISTS "${STAGE_DIR}/../../submodule/esp-mosaico-utils")
        set(MOSAICO_VIBE_ROOT "${STAGE_DIR}/../..")
    elseif(EXISTS "${STAGE_DIR}/../../../esp-mosaico-vibe/submodule/esp-mosaico-utils")
        set(MOSAICO_VIBE_ROOT "${STAGE_DIR}/../../../esp-mosaico-vibe")
    else()
        message(FATAL_ERROR "Set MOSAICO_VIBE_ROOT (env or -DMOSAICO_VIBE_ROOT=...) to your esp-mosaico-vibe checkout")
    endif()
endif()

set(MOSAICO_UTILS_ROOT "${MOSAICO_VIBE_ROOT}/submodule/esp-mosaico-utils")
set(MOSAICO_BSP_ROOT "${MOSAICO_VIBE_ROOT}/submodule/esp-mosaico-bsp")
set(MOSAICO_BOOT_SPLASH_IN_BOOTLOADER OFF)

list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_BSP_ROOT}/components/esp-mosaico-bsp"
    "${REPO}/components/emote_motion"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris")
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/main")
    list(APPEND EXTRA_COMPONENT_DIRS "${STAGE_DIR}/main")
endif()

include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_application.cmake")

list(APPEND SDKCONFIG_DEFAULTS "${STAGE_DIR}/sdkconfig.defaults")
set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components" APPEND)
idf_build_set_property(MINIMAL_BUILD ON)
