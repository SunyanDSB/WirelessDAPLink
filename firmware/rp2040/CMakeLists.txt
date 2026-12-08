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

# Machine-local tool paths (SDK, ARM toolchain, picotool). Untracked; see
# local.cmake.example. Placed before the SDK import so the paths take effect.
include(${CMAKE_CURRENT_LIST_DIR}/local.cmake OPTIONAL)

include(pico_sdk_import.cmake)

project(wireless_daplink_rp2040 C CXX ASM)

pico_sdk_init()

# Board, link and logging tunables live in src/config.h.

add_executable(wireless_daplink_rp2040
    src/main.c

    src/usb/usb_descriptors.c
    src/usb/dap_winusb.c
    src/usb/cdc_ports.c
    src/cfg/cfg_port.c
    src/link/wmp_uart.c
    src/link/wmp_link.c
    src/store/bind_store.c
    src/dap/dap_session.c
    src/log/wl_log.c
    src/log/usb_log.c

    ${CMAKE_CURRENT_LIST_DIR}/../../protocol/src/wl_wmp.c
    ${CMAKE_CURRENT_LIST_DIR}/../../protocol/src/wl_dap.c
    ${CMAKE_CURRENT_LIST_DIR}/third_party/lwrb/lwrb.c
)

target_include_directories(wireless_daplink_rp2040 PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/../../protocol/include
    ${CMAKE_CURRENT_LIST_DIR}/third_party
)

target_compile_definitions(wireless_daplink_rp2040 PRIVATE
    # Single-core use: Cortex-M0+ has no LDREX/STREX, so avoid C11 atomics.
    LWRB_DISABLE_ATOMIC=1
    # 1200-baud touch -> BOOTSEL, no button press
    PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1
    # vendor reset interface -> picotool reboot -u
    PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1
    # The application provides its own BOS/MS OS 2.0 descriptor (DAP + reset)
    # and its own usbd_app_driver_get_cb (DAP driver + reset driver).
    PICO_USB_RESET_SUPPORT_MS_OS_20_DESCRIPTOR=0
    PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=0
)

target_link_libraries(wireless_daplink_rp2040
    pico_stdlib
    hardware_uart
    hardware_dma
    hardware_flash
    pico_flash
    tinyusb_device
    pico_usb_reset
    pico_unique_id
)

# No UART stdio, no pico_stdio_usb: the app owns the USB stack and the log CDC.
pico_enable_stdio_uart(wireless_daplink_rp2040 0)
pico_enable_stdio_usb(wireless_daplink_rp2040 0)

pico_add_extra_outputs(wireless_daplink_rp2040)
