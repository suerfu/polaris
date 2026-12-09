cmake_minimum_required(VERSION 3.14)

# The version is defined here only; it sets the library SOVERSION, the package
# version file and the string returned by plrsController::GetVersion().
project(polaris VERSION 2.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(POLARIS_TOP_LEVEL ON)
else()
    set(POLARIS_TOP_LEVEL OFF)
endif()

# Default to an optimized build when no build type is given.
if(POLARIS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(POLARIS_BUILD_TESTS "Build polaris unit tests" ${POLARIS_TOP_LEVEL})
option(POLARIS_BUILD_EXAMPLES "Build the example modules (demo1/lib/librandom.so)" ${POLARIS_TOP_LEVEL})
option(POLARIS_RUN_LDCONFIG "Run ldconfig after installing into a system prefix as root" ON)


#------- dependencies -----------------------------------------------------------

find_package(Threads REQUIRED)

# TOML parser (header-only, used privately by ConfigParser).
# Uses an installed toml11 if available, otherwise downloads it at configure time.
find_package(toml11 4 QUIET)
if(NOT toml11_FOUND)
    include(FetchContent)
    FetchContent_Declare(toml11
        GIT_REPOSITORY https://github.com/ToruNiina/toml11.git
        GIT_TAG        v4.4.0
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(toml11)
endif()


#------- runtime library search path -----------------------------------------------
# Installed binaries find libpolaris relative to their own location, so polaris runs
# right after `make install` (no LD_LIBRARY_PATH or ldconfig needed) and the install
# tree can be moved. libpolaris also gets $ORIGIN so that its dlopen("libpolaris.so")
# of built-in modules works.

file(RELATIVE_PATH POLARIS_BIN_TO_LIB
    "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)


#------- library ------------------------------------------------------------------

file(GLOB POLARIS_SOURCES CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/*.cpp")

add_library(polaris SHARED ${POLARIS_SOURCES})
add_library(polaris::polaris ALIAS polaris)

target_include_directories(polaris PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/polaris>
)
target_compile_options(polaris PRIVATE -Wall)
target_compile_definitions(polaris PRIVATE POLARIS_VERSION="${PROJECT_VERSION}")
target_link_libraries(polaris
    PRIVATE toml11::toml11
    PUBLIC  Threads::Threads ${CMAKE_DL_LIBS}
)
set_target_properties(polaris PROPERTIES
    VERSION       ${PROJECT_VERSION}
    SOVERSION     ${PROJECT_VERSION_MAJOR}
    INSTALL_RPATH "$ORIGIN"
)


#------- executable ---------------------------------------------------------------

add_executable(polaris_bin exe/polaris.cpp)
target_link_libraries(polaris_bin PRIVATE polaris)
target_compile_options(polaris_bin PRIVATE -Wall)
set_target_properties(polaris_bin PROPERTIES
    OUTPUT_NAME   polaris
    INSTALL_RPATH "$ORIGIN/${POLARIS_BIN_TO_LIB}"
)


#------- examples -----------------------------------------------------------------
# demo1 builds librandom.so, used by demo0, demo1 and demo2. It can also be built on its
# own against an installed polaris (see demo1/CMakeLists.txt).

if(POLARIS_BUILD_EXAMPLES)
    add_subdirectory(demo1)
endif()


#------- tests --------------------------------------------------------------------

if(POLARIS_BUILD_TESTS)
    enable_testing()
    add_executable(testConfigParser exe/test/testConfigParser.cpp)
    target_link_libraries(testConfigParser PRIVATE polaris)
    add_test(NAME ConfigParser
        COMMAND testConfigParser ${PROJECT_SOURCE_DIR}
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    # Run each demo for 2 seconds with the polaris and librandom.so just built.
    if(POLARIS_BUILD_EXAMPLES)
        foreach(demo demo0 demo1)
            add_test(NAME ${demo}
                COMMAND polaris_bin --cfg ${demo}.toml --no-input -t 2
                WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/${demo})
            set_tests_properties(${demo} PROPERTIES
                TIMEOUT 60
                FAIL_REGULAR_EXPRESSION "Error|ERROR|Time out")
        endforeach()
    endif()

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(NAME cfg2toml
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/test_cfg2toml.py)
        # plrsModuleNetDAQ / plrsNetRecorder against the Python remote node
        add_test(NAME netdaq
            COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/test_netdaq.py $<TARGET_FILE:polaris_bin>)
        set_tests_properties(netdaq PROPERTIES TIMEOUT 300)
    endif()
endif()


#------- installation -------------------------------------------------------------
# cmake --install build [--prefix DIR]   (or: make install, sudo for /usr/local)
#   bin/polaris, bin/polaris-cfg2toml
#   lib/libpolaris.so*
#   include/polaris/*.h
#   lib/cmake/polaris/   (for find_package(polaris) in other CMake projects)

install(TARGETS polaris polaris_bin
    EXPORT polarisTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/polaris)

# Converter for legacy .cfg configuration files
install(PROGRAMS tools/cfg2toml.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME polaris-cfg2toml)

# Reference remote node for plrsModuleNetDAQ (also reads plrsNetRecorder files)
install(PROGRAMS tools/netdaq_node.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME polaris-netdaq-node)

set(POLARIS_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/polaris)

install(EXPORT polarisTargets
    FILE        polarisTargets.cmake
    NAMESPACE   polaris::
    DESTINATION ${POLARIS_CMAKE_DIR}
)
configure_package_config_file(
    ${PROJECT_SOURCE_DIR}/cmake/polarisConfig.cmake.in
    ${PROJECT_BINARY_DIR}/polarisConfig.cmake
    INSTALL_DESTINATION ${POLARIS_CMAKE_DIR}
    PATH_VARS CMAKE_INSTALL_INCLUDEDIR
)
write_basic_package_version_file(
    ${PROJECT_BINARY_DIR}/polarisConfigVersion.cmake
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${PROJECT_BINARY_DIR}/polarisConfig.cmake
    ${PROJECT_BINARY_DIR}/polarisConfigVersion.cmake
    DESTINATION ${POLARIS_CMAKE_DIR}
)

# Refresh the shared-library cache so that modules linked against libpolaris
# (e.g. the demo libraries) find it. Only when installing for real as root.
if(POLARIS_RUN_LDCONFIG AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    install(CODE [[
        if(NOT DEFINED ENV{DESTDIR} OR "$ENV{DESTDIR}" STREQUAL "")
            execute_process(COMMAND id -u OUTPUT_VARIABLE _uid OUTPUT_STRIP_TRAILING_WHITESPACE)
            find_program(_ldconfig ldconfig PATHS /sbin /usr/sbin)
            if(_uid STREQUAL "0" AND _ldconfig)
                message(STATUS "Running ldconfig")
                execute_process(COMMAND ${_ldconfig})
            endif()
        endif()
    ]])
endif()


#------- uninstall ----------------------------------------------------------------
# cmake --build build --target uninstall   (or: make uninstall)

if(POLARIS_TOP_LEVEL AND NOT TARGET uninstall)
    configure_file(${PROJECT_SOURCE_DIR}/cmake/uninstall.cmake.in
                   ${PROJECT_BINARY_DIR}/uninstall.cmake @ONLY)
    add_custom_target(uninstall
        COMMAND ${CMAKE_COMMAND} -P ${PROJECT_BINARY_DIR}/uninstall.cmake
        COMMENT "Removing files listed in install_manifest.txt")
endif()
