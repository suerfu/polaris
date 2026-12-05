# demo1: random-walk DAQ and recorder modules (librandom.so), also used by demo0 and demo2.
#
# Built automatically with polaris (option POLARIS_BUILD_EXAMPLES, ON by default), or on its
# own against an installed polaris:
#
#     cmake -S demo1 -B demo1/build [-DCMAKE_PREFIX_PATH=<polaris prefix>]
#     cmake --build demo1/build
#
# The library is written to demo1/lib/librandom.so, where the configuration files load it
# from (lib = "./lib/librandom.so" relative to demo1/), so run polaris from demo1/:
#
#     cd demo1 && polaris --cfg demo1.toml

cmake_minimum_required(VERSION 3.14)
project(polaris_demo1 LANGUAGES CXX)

if(NOT TARGET polaris::polaris)     # standalone build: use the installed polaris
    set(CMAKE_CXX_STANDARD 11)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    find_package(polaris 1.1.3 REQUIRED CONFIG)
endif()

add_library(random MODULE
    src/RandomWalkDAQ.cpp
    src/RandomWalkRecorder.cpp
)
target_include_directories(random PRIVATE include)
target_link_libraries(random PRIVATE polaris::polaris)
target_compile_options(random PRIVATE -Wall)

set(DEMO1_LIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/lib" CACHE PATH "Where librandom.so is placed")
set_target_properties(random PROPERTIES
    PREFIX "lib"
    LIBRARY_OUTPUT_DIRECTORY "${DEMO1_LIB_DIR}"
)
