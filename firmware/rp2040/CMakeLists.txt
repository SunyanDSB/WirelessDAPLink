cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================

set(PICO_BOARD pico CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(wireless_daplink_rp2040 C CXX ASM)

pico_sdk_init()

add_executable(wireless_daplink_rp2040
    src/main.c

    src/usb/usb_descriptors.c
    src/log/usb_log.c

    ${CMAKE_CURRENT_LIST_DIR}/../../protocol/src/wl_wmp.c
)

target_include_directories(wireless_daplink_rp2040 PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/../../protocol/include
)

target_compile_definitions(wireless_daplink_rp2040 PRIVATE
    # 1200-baud touch -> BOOTSEL, no button press
    PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1
    # vendor reset interface -> picotool reboot -u
    PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1
    PICO_USB_RESET_SUPPORT_MS_OS_20_DESCRIPTOR=1
    PICO_USB_RESET_MS_OS_20_DESCRIPTOR_ITF=2
    PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=1
)

target_link_libraries(wireless_daplink_rp2040
    pico_stdlib
    tinyusb_device
    pico_usb_reset
    pico_unique_id
)

# No UART stdio, no pico_stdio_usb: the app owns the USB stack and the log CDC.
pico_enable_stdio_uart(wireless_daplink_rp2040 0)
pico_enable_stdio_usb(wireless_daplink_rp2040 0)

pico_add_extra_outputs(wireless_daplink_rp2040)
