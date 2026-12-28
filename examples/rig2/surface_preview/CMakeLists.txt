cmake_minimum_required(VERSION 3.16)
project(kinetic2d_reference_capture C)

find_package(ZLIB REQUIRED)
add_subdirectory("${KINETIC2D_SOURCE}/components/emote_motion" emote_motion EXCLUDE_FROM_ALL)

add_executable(reference_capture capture.c)
target_include_directories(reference_capture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${KINETIC2D_SOURCE}/projects/tianyi_stage/main"
    "${KINETIC2D_SOURCE}/projects/tianyi_vmd/main")
target_compile_definitions(reference_capture PRIVATE K2D_HOST_PROBE)
target_link_libraries(reference_capture PRIVATE emote::motion ZLIB::ZLIB m)

add_library(surface SHARED mesh.c)
target_link_libraries(surface PRIVATE m)
