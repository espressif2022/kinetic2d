cmake_minimum_required(VERSION 3.16)
project(live_stage_host C CXX)
add_subdirectory(../../../components/emote_motion emote_motion EXCLUDE_FROM_ALL)
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
get_filename_component(TIANYI_VMD_MAIN "${CMAKE_CURRENT_LIST_DIR}/../../tianyi_vmd/main" ABSOLUTE)
enable_testing()

find_package(ZLIB REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_executable(stage_vmd_test
    vmd_test.cpp
    ../main/stage_vmd.cpp
    ../main/stage_fx.c
    ${TIANYI_VMD_MAIN}/demo.c
    ${TIANYI_VMD_MAIN}/dance_clock.cpp)
target_include_directories(stage_vmd_test PRIVATE ../main ${TIANYI_VMD_MAIN})
target_link_libraries(stage_vmd_test PRIVATE emote::motion ZLIB::ZLIB m)
target_compile_definitions(stage_vmd_test PRIVATE K2D_HOST_PROBE)
target_compile_options(stage_vmd_test PRIVATE -UNDEBUG -Wall -Wextra)

set(XIAOYOU_RIG2 "${CMAKE_CURRENT_BINARY_DIR}/xiaoyou.rig2")
add_test(NAME build_xiaoyou_rig2 COMMAND
    ${Python3_EXECUTABLE}
    ${REPO_ROOT}/tools/rig2/registered_art.py
    ${REPO_ROOT}/examples/rig2/xiaoyou/manifest.json
    ${XIAOYOU_RIG2})
set_tests_properties(build_xiaoyou_rig2 PROPERTIES FIXTURES_SETUP xiaoyou_rig2)

add_test(NAME stage_vmd_test COMMAND stage_vmd_test
    ${XIAOYOU_RIG2}
    ${TIANYI_VMD_MAIN})
set_tests_properties(stage_vmd_test PROPERTIES FIXTURES_REQUIRED xiaoyou_rig2)

add_executable(stage_concert concert.cpp ../main/stage_fx.c
    ${TIANYI_VMD_MAIN}/demo.c ${TIANYI_VMD_MAIN}/dance_clock.cpp)
target_include_directories(stage_concert PRIVATE ../main ${TIANYI_VMD_MAIN})
target_link_libraries(stage_concert PRIVATE emote::motion ZLIB::ZLIB m)
target_compile_options(stage_concert PRIVATE -Wall -Wextra)


set(DISPLAY_TESTS "${CMAKE_CURRENT_LIST_DIR}/../../common/tests")
add_executable(lcd_frame_test ${DISPLAY_TESTS}/lcd_frame_test.c)
target_include_directories(lcd_frame_test PRIVATE ${DISPLAY_TESTS}/include)
target_compile_options(lcd_frame_test PRIVATE -UNDEBUG -Wall -Wextra)
add_test(NAME lcd_frame_present COMMAND lcd_frame_test)

add_executable(showcase_playback_test ${DISPLAY_TESTS}/showcase_playback_test.cpp)
target_compile_options(showcase_playback_test PRIVATE -UNDEBUG -Wall -Wextra)
add_test(NAME showcase_playback_recovery COMMAND showcase_playback_test)
