cmake_minimum_required(VERSION 3.20)
project(IsaacPxrS3Resolver VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# --------------------------------------------------------------------------
# Include paths
#
# prepare.sh downloads headers into build/:
#   build/pxr-include/   — OpenUSD headers
#   build/aws-sdk-include/ — AWS SDK headers (if built from source)
# --------------------------------------------------------------------------

# Override paths (set by build.sh via -D flags)
set(PXR_INCLUDE_OVERRIDE "" CACHE PATH "pxr include dir (build/pxr-include/)")
set(AWS_INCLUDE_OVERRIDE "" CACHE PATH "AWS include dir (build/aws-sdk-include/)")

set(INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(PXR_INCLUDE_OVERRIDE AND EXISTS "${PXR_INCLUDE_OVERRIDE}/pxr/pxr.h")
    list(APPEND INCLUDE_DIRS ${PXR_INCLUDE_OVERRIDE})
    message(STATUS "pxr include: ${PXR_INCLUDE_OVERRIDE}")
endif()
if(AWS_INCLUDE_OVERRIDE AND EXISTS "${AWS_INCLUDE_OVERRIDE}/aws/core/Aws.h")
    list(APPEND INCLUDE_DIRS ${AWS_INCLUDE_OVERRIDE})
    message(STATUS "AWS include: ${AWS_INCLUDE_OVERRIDE}")
endif()

# --------------------------------------------------------------------------
# USD runtime libs (from Isaac Sim pip package)
# --------------------------------------------------------------------------
if(NOT USD_LIB_DIR)
    set(_VENV "$ENV{HOME}/Workspace/.venv_py311")
    file(GLOB _USD_LIBS_DIR "${_VENV}/lib/python3.11/site-packages/isaacsim/extscache/omni.usd.libs-*/bin")
    if(_USD_LIBS_DIR)
        list(GET _USD_LIBS_DIR 0 USD_LIB_DIR)
    endif()
endif()
message(STATUS "USD libs dir: ${USD_LIB_DIR}")

if(NOT EXISTS "${USD_LIB_DIR}/libusd_ar.so")
    message(FATAL_ERROR "Cannot find libusd_ar.so in USD_LIB_DIR: ${USD_LIB_DIR}\n"
        "Is Isaac Sim 5.1 installed? pip install isaacsim[all]==5.1.0")
endif()

foreach(_lib ar tf plug sdf)
    add_library(usd_${_lib} SHARED IMPORTED)
    set_target_properties(usd_${_lib} PROPERTIES
        IMPORTED_LOCATION "${USD_LIB_DIR}/libusd_${_lib}.so"
    )
    message(STATUS "  USD lib: libusd_${_lib}.so")
endforeach()

# Python headers (needed by boost::python references in USD headers)
find_package(Python3 3.11 EXACT COMPONENTS Development QUIET)
if(NOT Python3_FOUND)
    find_path(Python3_INCLUDE_DIRS "Python.h"
        PATHS /usr/include/python3.11 /usr/include/x86_64-linux-gnu/python3.11)
endif()
message(STATUS "Python3 include: ${Python3_INCLUDE_DIRS}")
list(APPEND INCLUDE_DIRS ${Python3_INCLUDE_DIRS})

# --------------------------------------------------------------------------
# AWS SDK for C++ (passed from build.sh via -DAWS_LIB_DIR=...)
# Default: release/lib/ (pre-built binaries shipped with the project)
# --------------------------------------------------------------------------
set(AWS_LIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/release/lib" CACHE PATH
    "Directory containing AWS SDK .so files")

if(NOT EXISTS "${AWS_LIB_DIR}/libaws-cpp-sdk-core.so")
    message(FATAL_ERROR "AWS SDK libs not found at: ${AWS_LIB_DIR}\n"
        "Either use release/lib/ or build with: scripts/build_aws_sdk.sh --output-dir build")
endif()

file(GLOB _AWS_SO_COUNT "${AWS_LIB_DIR}/lib*.so")
list(LENGTH _AWS_SO_COUNT _AWS_COUNT)
message(STATUS "AWS SDK libs: ${AWS_LIB_DIR} (${_AWS_COUNT} files)")

# --------------------------------------------------------------------------
# s3Resolver shared library
# --------------------------------------------------------------------------
add_library(s3Resolver SHARED
    src/s3Resolver.cpp
    src/s3Cache.cpp
    src/s3Client.cpp
)

target_include_directories(s3Resolver PRIVATE ${INCLUDE_DIRS})

find_package(Threads REQUIRED)

target_link_directories(s3Resolver PRIVATE ${AWS_LIB_DIR})
target_link_libraries(s3Resolver PRIVATE
    usd_ar usd_tf usd_plug usd_sdf
    aws-cpp-sdk-s3 aws-cpp-sdk-sts aws-cpp-sdk-kms
    aws-cpp-sdk-transfer aws-cpp-sdk-core aws-crt-cpp
    Threads::Threads
)

set_target_properties(s3Resolver PROPERTIES
    PREFIX ""
    OUTPUT_NAME "s3Resolver"
    BUILD_RPATH "${AWS_LIB_DIR};${USD_LIB_DIR}"
)
