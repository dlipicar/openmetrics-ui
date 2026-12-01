cmake_minimum_required(VERSION 3.14)
project(OpenmetricsUiPlugin LANGUAGES CXX)

if(DEFINED ENV{LOGOS_MODULE_BUILDER_ROOT})
    include($ENV{LOGOS_MODULE_BUILDER_ROOT}/cmake/LogosModule.cmake)
else()
    message(FATAL_ERROR "LogosModule.cmake not found. Set LOGOS_MODULE_BUILDER_ROOT.")
endif()

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/metadata.json" METADATA_JSON)
string(JSON MODULE_NAME GET ${METADATA_JSON} name)

set(CMAKE_AUTORCC ON)

logos_module(
    NAME ${MODULE_NAME}
    REP_FILE src/openmetrics_ui.rep
    SOURCES
        src/openmetrics_ui_backend.h
        src/openmetrics_ui_backend.cpp
        src/dashboards.qrc
    INCLUDE_DIRS
        src
)

find_package(Qt6 REQUIRED COMPONENTS Network)
target_link_libraries(${MODULE_NAME}_module_plugin PRIVATE Qt6::Network)
