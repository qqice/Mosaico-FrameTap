cmake_minimum_required(VERSION 3.22)
include("$ENV{IDF_PATH}/tools/cmake/project.cmake")
idf_build_set_property(MINIMAL_BUILD ON)
project(mosaico_frametap)

# Check the resolved Kconfig, not just the requested defaults. This applies to
# both entry points and every CMake regeneration before Ninja compiles.
foreach(setting IN ITEMS
    IDF_TARGET=esp32s31 PARTITION_TABLE_CUSTOM=y PARTITION_TABLE_OFFSET=0x9000
    LWIP_TCPIP_RECVMBOX_SIZE=64 LWIP_UDP_RECVMBOX_SIZE=64
    SPIRAM=y SPIRAM_MODE_OCT=y SPIRAM_SPEED_200M=y SPIRAM_MALLOC_RESERVE_INTERNAL=98304)
    string(REPLACE "=" ";" fields "${setting}")
    list(GET fields 0 key)
    list(GET fields 1 expected)
    idf_build_get_config(actual CONFIG_${key})
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "CONFIG_${key} must be ${expected}; resolved '${actual}'")
    endif()
endforeach()
idf_build_get_config(rollback CONFIG_BOOTLOADER_APP_ROLLBACK)
idf_build_get_config(old_rollback CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
if(rollback OR old_rollback)
    message(FATAL_ERROR "OTA app rollback must be off for the factory-only app layout")
endif()
partition_table_get_partition_info(factory_offset "--partition-type app --partition-subtype factory" "offset")
if(NOT factory_offset STREQUAL "0x20000")
    message(FATAL_ERROR "Factory app must start at 0x20000; resolved '${factory_offset}'")
endif()
message(STATUS "FrameTap guardrails: esp32s31, table 0x9000/factory 0x20000, mailboxes 64/64, Octal PSRAM 200 MHz (98304 internal reserve), rollback off")

# Preserve managed/SDK sources. Scope the minimum-delay adapter to BMI270 only.
idf_component_get_property(bmi_lib espressif__bmi270 COMPONENT_LIB)
idf_component_get_property(bmi_dir espressif__bmi270 COMPONENT_DIR)
set_property(SOURCE "${bmi_dir}/src/bmi270.c" TARGET_DIRECTORY ${bmi_lib}
    APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_SOURCE_DIR}/main/oft_bmi_delay.h" "-DOFT_BMI_DELAY_OVERRIDE=1")
