set(ASSETS_BIN "${CMAKE_BINARY_DIR}/assets.bin")
set(PACK_ASSETS_SCRIPT "${STAGE_DIR}/scripts/pack_assets.py")
set(VMD_DIR "${STAGE_DIR}/../tianyi_vmd/main")
file(GLOB STAGE_ASSET_INPUTS CONFIGURE_DEPENDS LIST_DIRECTORIES false "${STAGE_DIR}/wardrobe/*")
idf_component_get_property(STAGE_FONT_DIR 78__xiaozhi-fonts COMPONENT_DIR)
set(STAGE_FONT_FILE "${STAGE_FONT_DIR}/cbin/font_noto_sans_common_16_4.bin")

set(TIANYI_PRIMARY_ROLE "" CACHE FILEPATH "Optional RIG2 primary (defaults to examples/rig2/xiaoyou/manifest.json)")
set(TIANYI_SECOND_ROLE "" CACHE FILEPATH "Optional RIG2 companion for the primary")
set(TIANYI_HAND_ATLAS "" CACHE FILEPATH "Optional shared HND1 atlas")
set(TIANYI_STAGE_BACKGROUND "" CACHE FILEPATH "Optional 480x480 ZBG1 stage background")
set(stage_pack_args)
set(stage_pack_deps)
if(TIANYI_STAGE_BACKGROUND)
    list(APPEND stage_pack_args --background "${TIANYI_STAGE_BACKGROUND}")
    list(APPEND stage_pack_deps "${TIANYI_STAGE_BACKGROUND}")
endif()
if(TIANYI_PRIMARY_ROLE)
    list(APPEND stage_pack_args --primary-rig "${TIANYI_PRIMARY_ROLE}")
    list(APPEND stage_pack_deps "${TIANYI_PRIMARY_ROLE}")
else()
    set(TIANYI_DEFAULT_PRIMARY "${REPO}/examples/rig2/xiaoyou/manifest.json")
    list(APPEND stage_pack_args --primary-rig "${TIANYI_DEFAULT_PRIMARY}")
    list(APPEND stage_pack_deps "${TIANYI_DEFAULT_PRIMARY}")
endif()
if(TIANYI_SECOND_ROLE)
    list(APPEND stage_pack_args --role-rig "${TIANYI_SECOND_ROLE}")
    list(APPEND stage_pack_deps "${TIANYI_SECOND_ROLE}")
endif()
if(TIANYI_HAND_ATLAS)
    list(APPEND stage_pack_args --hand-atlas "${TIANYI_HAND_ATLAS}")
    list(APPEND stage_pack_deps "${TIANYI_HAND_ATLAS}")
endif()

add_custom_command(
    OUTPUT "${ASSETS_BIN}"
    COMMAND python3 "${PACK_ASSETS_SCRIPT}"
            --output "${ASSETS_BIN}"
            --depfile "${ASSETS_BIN}.d"
            --partition-size 0xaf0000
            --font-file "${STAGE_FONT_FILE}"
            ${stage_pack_args}
    DEPFILE "${ASSETS_BIN}.d"
    DEPENDS
        "${PACK_ASSETS_SCRIPT}"
        ${STAGE_ASSET_INPUTS}
        "${STAGE_DIR}/host/vmd_test.cpp"
        "${VMD_DIR}/demo.c"
        "${REPO}/tools/release_io.py"
        "${REPO}/tools/rig2/registered_art.py"
        "${REPO}/tools/rig2/hand_atlas.py"
        ${stage_pack_deps}
        "${VMD_DIR}/dance.bin"
        "${VMD_DIR}/extra.bin"
        "${VMD_DIR}/fingers.bin"
        "${VMD_DIR}/idle_vrma.bin"
        "${STAGE_DIR}/main/stage_ui_text.h"
        "${STAGE_FONT_FILE}"
        "${STAGE_FONT_DIR}/scripts/glyph_provider.py"
    COMMENT "Packing Tianyi Live Stage resources and UI font"
    VERBATIM)

add_custom_target(stage_assets ALL DEPENDS "${ASSETS_BIN}")
add_dependencies(app stage_assets)
esptool_py_flash_to_partition(flash "assets" "${ASSETS_BIN}")

set_property(GLOBAL APPEND PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_LABELS "assets")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_assets_IMAGE "${ASSETS_BIN}")
set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_DATA_assets_TARGET "stage_assets")
