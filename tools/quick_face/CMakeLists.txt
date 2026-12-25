cmake_minimum_required(VERSION 3.16)
project(kinetic2d_quick_face_frame C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT TARGET emote::motion)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../components/emote_motion"
                     "${CMAKE_CURRENT_BINARY_DIR}/emote_motion")
endif()

add_executable(rig_frame frame.c)
target_link_libraries(rig_frame PRIVATE emote::motion m)
target_compile_options(rig_frame PRIVATE -Wall -Wextra -Wno-unused-parameter)
