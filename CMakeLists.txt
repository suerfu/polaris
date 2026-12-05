cmake_minimum_required(VERSION 3.14)
project(polaris)

# Add /usr/local/lib/cmake to the CMAKE_PREFIX_PATH
list(APPEND CMAKE_PREFIX_PATH "/usr/local/lib/cmake")

set(SOMAJOR 1)
set(SOMINOR 1)
set(SOPATCH 3)
set(LIBNAME "${PROJECT_NAME}.so.${SOMAJOR}.${SOMINOR}.${SOPATCH}")

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_FLAGS "-Wall")

# Include directories
include_directories(include)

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

# Collect source files
file(GLOB CPP_FILES "src/*.cpp")

# Create library
add_library(${PROJECT_NAME} SHARED ${CPP_FILES})
set_target_properties(${PROJECT_NAME} PROPERTIES
    OUTPUT_NAME "${PROJECT_NAME}"
    VERSION "${SOMAJOR}.${SOMINOR}.${SOPATCH}"
    SOVERSION "${SOMAJOR}"
)

# Linker flags
target_link_libraries(${PROJECT_NAME} PRIVATE toml11::toml11)
target_link_libraries(${PROJECT_NAME} PUBLIC pthread dl)

# Build the executable
add_executable(${PROJECT_NAME}_bin exe/${PROJECT_NAME}.cpp)

set_target_properties(${PROJECT_NAME}_bin PROPERTIES
    OUTPUT_NAME "${PROJECT_NAME}"
    )

target_link_libraries(${PROJECT_NAME}_bin ${PROJECT_NAME})

# Tests
option(POLARIS_BUILD_TESTS "Build polaris unit tests" ON)
if(POLARIS_BUILD_TESTS)
    enable_testing()
    add_executable(testConfigParser exe/test/testConfigParser.cpp)
    target_link_libraries(testConfigParser ${PROJECT_NAME})
    add_test(NAME ConfigParser
        COMMAND testConfigParser ${CMAKE_CURRENT_SOURCE_DIR}
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(NAME cfg2toml
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_cfg2toml.py)
    endif()
endif()

# Installation prefix
set(INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}" CACHE PATH "Installation directory prefix")

# Export the targets to a file
install(TARGETS ${PROJECT_NAME} ${PROJECT_NAME}_bin
    EXPORT polarisTargets
    RUNTIME DESTINATION ${INSTALL_PREFIX}/bin
    LIBRARY DESTINATION ${INSTALL_PREFIX}/lib
    ARCHIVE DESTINATION ${INSTALL_PREFIX}/lib
)
install(DIRECTORY include/ DESTINATION ${INSTALL_PREFIX}/include/${PROJECT_NAME})

# Converter for legacy .cfg configuration files
install(PROGRAMS tools/cfg2toml.py DESTINATION ${INSTALL_PREFIX}/bin RENAME polaris-cfg2toml)

# Install the export file
install(EXPORT polarisTargets
    FILE polarisTargets.cmake
    NAMESPACE polaris::
    DESTINATION lib/cmake/polaris
)

# Create and install polarisConfig.cmake file
include(CMakePackageConfigHelpers)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/polarisConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/polarisConfig.cmake"
    INSTALL_DESTINATION lib/cmake/polaris
)

# Install the configuration file
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/polarisConfig.cmake"
    DESTINATION lib/cmake/polaris
)

# Uninstall target
add_custom_target(uninstall
    COMMAND xargs rm < install_manifest.txt
    COMMAND rm -rf ${INSTALL_PREFIX}/include/${PROJECT_NAME}
    VERBATIM
)

# Clean target
add_custom_target(clean-all
    COMMAND ${CMAKE_MAKE_PROGRAM} clean
    COMMAND rm -rf ${CMAKE_BINARY_DIR}/CMakeFiles
    COMMAND rm -rf ${CMAKE_BINARY_DIR}/Makefile
    COMMAND rm -rf ${CMAKE_BINARY_DIR}/cmake_install.cmake
    COMMAND rm -rf ${PROJECT_NAME}_exec
    VERBATIM
)
