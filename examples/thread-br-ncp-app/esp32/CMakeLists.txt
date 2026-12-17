# Copyright (c) 2026 Project CHIP Authors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.22)

get_filename_component(CHIP_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(ncp_updater "$ENV{IDF_PATH}/examples/openthread/ot_common_components/ot_ncp_update")
if(NOT EXISTS "${ncp_updater}/CMakeLists.txt")
    message(FATAL_ERROR "ESP-IDF with the Matter NCP Host and updater changes is required. See README.md.")
endif()
if(NOT DEFINED NCP_BUILD_DIR)
    set(NCP_BUILD_DIR "$ENV{IDF_PATH}/examples/openthread/ot_ncp/build")
endif()
set(ncp_sdkconfig "${NCP_BUILD_DIR}/config/sdkconfig.h")
if(NOT IS_ABSOLUTE "${NCP_BUILD_DIR}" OR NOT EXISTS "${NCP_BUILD_DIR}/flash_args" OR NOT EXISTS "${ncp_sdkconfig}")
    message(FATAL_ERROR "Expected an absolute ESP32-H2 ot_ncp build directory containing flash_args and config/sdkconfig.h, "
                        "got '${NCP_BUILD_DIR}'. Build ot_ncp or set NCP_BUILD_DIR to its absolute build directory.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ncp_sdkconfig}")
file(STRINGS "${ncp_sdkconfig}" ncp_br_config REGEX "^#define CONFIG_OPENTHREAD_NCP_BR 1$")
if(NOT ncp_br_config)
    message(FATAL_ERROR "The H2 firmware at '${NCP_BUILD_DIR}' requires CONFIG_OPENTHREAD_NCP_BR=y. "
                        "Build ot_ncp with sdkconfig.defaults and sdkconfig.ci.tbr_board using a fresh SDKCONFIG. See README.md.")
endif()
file(STRINGS "${ncp_sdkconfig}" ncp_cli_config REGEX "^#define CONFIG_OPENTHREAD_NCP_CLI_STREAM 1$")
if(NOT ncp_cli_config)
    message(FATAL_ERROR "The H2 firmware at '${NCP_BUILD_DIR}' requires CONFIG_OPENTHREAD_NCP_CLI_STREAM=y for NCP factory reset.")
endif()

list(APPEND EXTRA_COMPONENT_DIRS "${CHIP_ROOT}/config/esp32/components" "${ncp_updater}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(chip-thread-br-ncp-app)

if(NOT IDF_TARGET STREQUAL "esp32s3" OR NOT CONFIG_OPENTHREAD_NCP_HOST_BR OR CONFIG_OPENTHREAD_ENABLED)
    message(FATAL_ERROR "This project requires the ESP32-S3 OpenThread NCP Host BR configuration.")
endif()
if(NOT CONFIG_LWIP_IPV6_NUM_ADDRESSES EQUAL 8 OR CONFIG_LWIP_NETIF_STATUS_CALLBACK)
    message(FATAL_ERROR "Use the lwIP netif layout of the ESP-IDF NCP BR library (eight IPv6 addresses and no status callback).")
endif()

idf_build_set_property(CXX_COMPILE_OPTIONS "-std=gnu++17;-Os;-DCHIP_HAVE_CONFIG_H" APPEND)
idf_build_set_property(C_COMPILE_OPTIONS "-Os" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-Wno-format-nonliteral;-Wno-format-security;-Wno-error=maybe-uninitialized" APPEND)
