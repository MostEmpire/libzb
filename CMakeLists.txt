# libzb.a: the Zigbee PRO stack -- MAC, NWK, APS, ZDO, security, Green Power --
# a re-implementation of Telink's libzb_router.a. See README.md.
# Uses the libdrv interface (aes_drv.h, sdk_register.h) and the tc32-common
# headers.
#
# On its own:   cmake -G Ninja -S . -B build/cmake && cmake --build build/cmake
# Inside a parent project, which sets TC32_COMMON_DIR and LIBDRV_DIR before
# add_subdirectory().
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # Built on its own: the dependencies come from the submodules in deps/.
  if(NOT DEFINED TC32_COMMON_DIR)
    set(TC32_COMMON_DIR "${CMAKE_CURRENT_LIST_DIR}/deps/tc32-common")
  endif()
  if(NOT DEFINED LIBDRV_DIR)
    set(LIBDRV_DIR "${CMAKE_CURRENT_LIST_DIR}/deps/libdrv")
  endif()
  if(NOT EXISTS "${TC32_COMMON_DIR}/cmake/tc32-toolchain.cmake"
     OR NOT EXISTS "${LIBDRV_DIR}/include")
    message(FATAL_ERROR "deps/ is empty: run `git submodule update --init`.")
  endif()
  set(CMAKE_TOOLCHAIN_FILE "${TC32_COMMON_DIR}/cmake/tc32-toolchain.cmake")
endif()
project(libzb C)
include("${TC32_COMMON_DIR}/cmake/tc32-common.cmake")

file(GLOB _sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/src/*.c")
tc32_library(libzb libzb
  SOURCES ${_sources}
  INCLUDES include "${LIBDRV_DIR}/include" "${TC32_COMMON_DIR}/include"
  PUBLIC_INCLUDES "${CMAKE_CURRENT_LIST_DIR}/include")
