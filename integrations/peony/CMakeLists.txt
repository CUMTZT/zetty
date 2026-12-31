cmake_minimum_required(VERSION 3.16)

project(peony-menu-plugin-zetty LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt5 REQUIRED COMPONENTS Core Gui Widgets)

set(PEONY_INCLUDE_DIR "" CACHE PATH "Path containing peony-qt/menu-plugin-iface.h")
find_path(RESOLVED_PEONY_INCLUDE_DIR
    NAMES menu-plugin-iface.h
    HINTS "${PEONY_INCLUDE_DIR}"
    PATH_SUFFIXES peony-qt
)
if(NOT RESOLVED_PEONY_INCLUDE_DIR)
    message(FATAL_ERROR "Peony headers not found. Install libpeony-dev or pass -DPEONY_INCLUDE_DIR=/path/to/usr/include/peony-qt.")
endif()

add_library(peony-menu-plugin-zetty MODULE
    ZettyMenuPlugin.h
    ZettyMenuPlugin.cpp
    zetty-menu-plugin.json
)
target_include_directories(peony-menu-plugin-zetty PRIVATE "${RESOLVED_PEONY_INCLUDE_DIR}")
target_link_libraries(peony-menu-plugin-zetty PRIVATE Qt5::Core Qt5::Gui Qt5::Widgets)
set_target_properties(peony-menu-plugin-zetty PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "peony-menu-plugin-zetty"
)

include(GNUInstallDirs)
install(TARGETS peony-menu-plugin-zetty
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/peony-extensions"
)
