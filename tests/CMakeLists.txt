cmake_minimum_required(VERSION 3.13)

project(wl_protocol_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

enable_testing()

add_executable(wmp_tests
    protocol/test_wmp.c
    ${CMAKE_CURRENT_LIST_DIR}/../protocol/src/wl_wmp.c
)

target_include_directories(wmp_tests PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../protocol/include
)

if(MSVC)
    target_compile_options(wmp_tests PRIVATE /W4)
else()
    target_compile_options(wmp_tests PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME wmp COMMAND wmp_tests)
