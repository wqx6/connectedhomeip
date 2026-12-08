# Copyright (c) 2026 Project CHIP Authors
# SPDX-License-Identifier: Apache-2.0

get_filename_component(CHIP_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(esp32_examples "${CHIP_ROOT}/examples/platform/esp32")
set(common_generated "${CHIP_ROOT}/zzz_generated/app-common/app-common/zap-generated")

idf_component_register(
    SRC_DIRS "." "${esp32_examples}/common" "${esp32_examples}/ota" "${esp32_examples}/shell_extension"
             "${CHIP_ROOT}/examples/providers"
             "${common_generated}" "${common_generated}/attributes"
    PRIV_INCLUDE_DIRS "${esp32_examples}" "${CHIP_ROOT}/examples/providers")

target_compile_options(${COMPONENT_LIB} PRIVATE "-Wno-missing-field-initializers")

include("${CHIP_ROOT}/src/app/chip_data_model.cmake")
chip_configure_data_model(${COMPONENT_LIB}
    ZAP_FILE "${CMAKE_CURRENT_LIST_DIR}/../thread-br-ncp-app.zap"
    EXTERNAL_CLUSTERS THREAD_NETWORK_DIAGNOSTICS_CLUSTER)
