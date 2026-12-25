cmake_minimum_required(VERSION 3.16)

include(cmake/setup.cmake)
add_compile_definitions(BTA_AV_MAX_A2DP_MTU=640)
project(tianyi_stage VERSION 0.1.0)
include(cmake/assets.cmake)
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/system_update.cmake")
