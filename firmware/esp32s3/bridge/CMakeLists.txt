cmake_minimum_required(VERSION 3.16)

# Shared components for bridge and node
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(wl_bridge)
