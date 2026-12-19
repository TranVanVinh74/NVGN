cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(COMPONENTS main)
project(swms_dht11_demo)
# The registry package includes the POSIX CLI. ESP-IDF only needs the codec.
idf_component_get_property(heatshrink_lib laride__heatshrink COMPONENT_LIB)
get_target_property(heatshrink_sources ${heatshrink_lib} SOURCES)
list(FILTER heatshrink_sources EXCLUDE REGEX "(^|/)heatshrink[.]c$")
set_property(TARGET ${heatshrink_lib} PROPERTY SOURCES ${heatshrink_sources})
