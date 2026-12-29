cmake_minimum_required(VERSION 3.16)
project(tianyi_host C CXX)
add_subdirectory(../../../components/emote_motion emote_motion EXCLUDE_FROM_ALL)
get_filename_component(TIANYI_VMD_MAIN "${CMAKE_CURRENT_LIST_DIR}/../../tianyi_vmd/main" ABSOLUTE)
add_executable(stage_inject inject.c ../main/stage_dance.c ../main/stage_ems1.c ../main/stage_fx.c)
target_include_directories(stage_inject PRIVATE ../main)
target_link_libraries(stage_inject PRIVATE emote::motion m)
target_compile_options(stage_inject PRIVATE -UNDEBUG -Wall -Wextra)
enable_testing()
add_test(NAME stage_inject COMMAND stage_inject ${CMAKE_CURRENT_SOURCE_DIR}/../wardrobe/tianyi_live.ems1)

find_package(ZLIB REQUIRED)
add_executable(stage_vmd_test
    vmd_test.cpp
    ../main/stage_vmd.cpp
    ../main/stage_fx.c
    ../main/stage_ems1.c
    ${TIANYI_VMD_MAIN}/demo.c
    ${TIANYI_VMD_MAIN}/dance_clock.cpp)
target_include_directories(stage_vmd_test PRIVATE ../main ${TIANYI_VMD_MAIN})
target_link_libraries(stage_vmd_test PRIVATE emote::motion ZLIB::ZLIB m)
target_compile_definitions(stage_vmd_test PRIVATE K2D_HOST_PROBE)
target_compile_options(stage_vmd_test PRIVATE -UNDEBUG -Wall -Wextra)
add_test(NAME stage_vmd_test COMMAND stage_vmd_test
    ${CMAKE_CURRENT_SOURCE_DIR}/../wardrobe/tianyi_live.ems1
    ${TIANYI_VMD_MAIN})

add_executable(stage_concert concert.cpp ../main/stage_fx.c ../main/stage_ems1.c
    ${TIANYI_VMD_MAIN}/demo.c ${TIANYI_VMD_MAIN}/dance_clock.cpp)
target_include_directories(stage_concert PRIVATE ../main ${TIANYI_VMD_MAIN})
target_link_libraries(stage_concert PRIVATE emote::motion ZLIB::ZLIB m)
target_compile_options(stage_concert PRIVATE -Wall -Wextra)

add_executable(stage_capture capture.c ../main/stage_dance.c ../main/stage_ems1.c ../main/stage_fx.c)
target_include_directories(stage_capture PRIVATE ../main)
target_link_libraries(stage_capture PRIVATE emote::motion ZLIB::ZLIB m)
target_compile_options(stage_capture PRIVATE -UNDEBUG -Wall -Wextra)

option(TIANYI_STUDIO "Build the interactive localhost stage" OFF)
if(TIANYI_STUDIO)
    find_package(PNG REQUIRED)
    find_package(JPEG REQUIRED)
    set_target_properties(emote_motion PROPERTIES POSITION_INDEPENDENT_CODE TRUE)
    add_library(tianyi_studio SHARED studio.c ../main/stage_dance.c ../main/stage_ems1.c ../main/stage_fx.c)
    target_include_directories(tianyi_studio PRIVATE ../main)
    target_link_libraries(tianyi_studio PRIVATE emote::motion PNG::PNG JPEG::JPEG ZLIB::ZLIB m)
    target_compile_options(tianyi_studio PRIVATE -UNDEBUG -Wall -Wextra)
endif()
