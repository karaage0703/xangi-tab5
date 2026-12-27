cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/.deps/microlink/components/microlink"
                         "${CMAKE_CURRENT_LIST_DIR}/.deps/microlink/components/microlink/components/wireguard_lwip")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xangi_tab5)
