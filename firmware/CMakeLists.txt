cmake_minimum_required(VERSION 3.16)
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/version.txt PROJECT_VER LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/version.txt)   # a bump reconfigures
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(everyday-stick)
# LVGL's software renderer is the UI hot path: build it with -O2 while the rest stays -Os (~+120 KB flash).
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
#target_compile_options(${lvgl_lib} PRIVATE -O2)
