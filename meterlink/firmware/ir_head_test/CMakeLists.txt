cmake_minimum_required(VERSION 3.16)

# Reuse the protocol codec from the main MeterLink firmware without changing
# the production application's pin map.
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../components/meter_protocol")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(meterlink_ir_head_test)
