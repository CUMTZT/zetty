cmake_minimum_required(VERSION 3.16)

project(zerminal VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ZERMINAL_BUILD_TESTS "Build the zerminal test suite" ON)

find_package(Qt5 5.12 REQUIRED COMPONENTS Core Gui Widgets Test)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_path(LIBSSH2_INCLUDE_DIR libssh2.h)
find_library(LIBSSH2_LIBRARY ssh2)
if(NOT LIBSSH2_INCLUDE_DIR OR NOT LIBSSH2_LIBRARY)
    message(FATAL_ERROR "libssh2 development files were not found. Set CMAKE_PREFIX_PATH to the kit that contains libssh2.h and libssh2.so.")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/Version.h"
    @ONLY
)

set(ZERMINAL_CORE_SOURCES
    src/core/Models.h
    src/core/ConfigStore.h
    src/core/ConfigStore.cpp
    src/core/SshCommandBuilder.h
    src/core/SshCommandBuilder.cpp
    src/core/SessionLauncher.h
    src/core/SessionLauncher.cpp
    src/core/PtyProcess.h
    src/core/PtyProcess.cpp
    src/core/TerminalEmulator.h
    src/core/TerminalEmulator.cpp
    src/core/CredentialVault.h
    src/core/CredentialVault.cpp
    src/core/SshPrompt.h
    src/core/SftpTypes.h
    src/core/SftpClient.h
    src/core/SftpClient.cpp
    src/core/BuiltinSshBackend.h
    src/core/BuiltinSshBackend.cpp
)

add_library(zerminal_core STATIC ${ZERMINAL_CORE_SOURCES})
target_include_directories(zerminal_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
        "${LIBSSH2_INCLUDE_DIR}"
)
target_link_libraries(zerminal_core
    PUBLIC
        Qt5::Core
        Qt5::Gui
        OpenSSL::Crypto
        ${LIBSSH2_LIBRARY}
        Threads::Threads
        util
)

set(ZERMINAL_UI_SOURCES
    src/ui/Theme.h
    src/ui/Theme.cpp
    src/ui/IconPainter.h
    src/ui/IconPainter.cpp
    src/ui/IconButton.h
    src/ui/IconButton.cpp
    src/ui/FramedWindow.h
    src/ui/FramedWindow.cpp
    src/ui/ZDialog.h
    src/ui/ZDialog.cpp
    src/ui/ZTabBar.h
    src/ui/ZTabBar.cpp
    src/ui/TitleBar.h
    src/ui/TitleBar.cpp
    src/ui/TerminalView.h
    src/ui/TerminalView.cpp
    src/ui/Pane.h
    src/ui/Pane.cpp
    src/ui/SftpPanel.h
    src/ui/SftpPanel.cpp
    src/ui/TabPage.h
    src/ui/TabPage.cpp
    src/ui/SettingsDialog.h
    src/ui/SettingsDialog.cpp
    src/ui/ProfileSelectorDialog.h
    src/ui/ProfileSelectorDialog.cpp
    src/ui/Editors.h
    src/ui/Editors.cpp
    src/ui/ProfileEditorForm.ui
    src/ui/JumpHostEditorForm.ui
    src/ui/SettingsAppearancePage.ui
    src/ui/SettingsTerminalPage.ui
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
)

add_executable(zerminal
    src/main.cpp
    ${ZERMINAL_UI_SOURCES}
    resources/resources.qrc
)
target_include_directories(zerminal PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(zerminal PRIVATE zerminal_core Qt5::Widgets Qt5::Gui Qt5::Core)
target_compile_definitions(zerminal PRIVATE ZERMINAL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

install(TARGETS zerminal RUNTIME DESTINATION bin)
install(FILES assets/zerminal.desktop DESTINATION share/applications)
install(FILES assets/zerminal.png DESTINATION share/icons/hicolor/256x256/apps RENAME zerminal.png)
install(FILES assets/zerminal.svg DESTINATION share/icons/hicolor/scalable/apps)
install(FILES README.md docs/ARCHITECTURE.md DESTINATION share/doc/zerminal)
install(FILES assets/fonts/OFL.txt DESTINATION share/doc/zerminal RENAME JetBrainsMono-OFL.txt)

if(ZERMINAL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
