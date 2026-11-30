cmake_minimum_required(VERSION 3.20)

set(ENV{IDF_COMPONENT_MANAGER} "0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# espp components (switch2_pro and friends) + esp-mqtt, vendored under components/
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")
set(COMPONENTS "main esptool_py" CACHE STRING "Components to build")

project(switch2wake)
set(CMAKE_CXX_STANDARD 23)
