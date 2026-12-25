idf_component_register(SRCS "main.c" "portrait.c" INCLUDE_DIRS "."
                       REQUIRES emote_motion esp_timer esp_psram)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(KINETIC2D_AVATAR "${CMAKE_CURRENT_LIST_DIR}/../../../projects/quick_face_showcase/assets/bust02.ems1"
        CACHE FILEPATH "Quick Face EMS1 portrait")
    target_add_binary_data(${COMPONENT_LIB} "${KINETIC2D_AVATAR}" BINARY RENAME_TO avatar ALIGN 4)
endif()
