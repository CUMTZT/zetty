cmake_minimum_required(VERSION 3.16)

project(zetty VERSION 0.2.3 LANGUAGES CXX)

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

option(ZETTY_BUILD_TESTS "Build the zetty test suite" ON)
option(ZETTY_ENABLE_SANITIZERS "Enable ASan + UBSan for Debug/CI builds" OFF)
option(ZETTY_ENABLE_TSAN "Enable ThreadSanitizer for CI builds" OFF)
option(ZETTY_ENABLE_HARDENING "Enable PIE, Full RELRO and _FORTIFY_SOURCE" ON)

if(ZETTY_ENABLE_HARDENING AND NOT APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    add_link_options(-pie -Wl,-z,relro,-z,now)
    add_compile_options($<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=2>)
endif()

if(ZETTY_ENABLE_SANITIZERS AND ZETTY_ENABLE_TSAN)
    message(FATAL_ERROR "ASan/UBSan and TSan cannot be enabled together.")
endif()
if(ZETTY_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-optimize-sibling-calls)
    add_link_options(-fsanitize=address,undefined)
endif()
if(ZETTY_ENABLE_TSAN AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

set(ZETTY_QT_MAJOR "" CACHE STRING "Qt major version to use (5 or 6); empty auto-detects, preferring Qt6")
if(ZETTY_QT_MAJOR STREQUAL "6")
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Test Concurrent)
    set(ZETTY_QT Qt6)
elseif(ZETTY_QT_MAJOR STREQUAL "5")
    # Deliberately do not pin a Qt 5 minor/patch version; use whatever Qt 5
    # development kit was found by CMake.
    find_package(Qt5 REQUIRED COMPONENTS Core Gui Widgets Network Test Concurrent)
    set(ZETTY_QT Qt5)
else()
    find_package(Qt6 QUIET COMPONENTS Core Gui Widgets Network Test Concurrent)
    if(Qt6_FOUND)
        set(ZETTY_QT Qt6)
    else()
        # Same as the explicit Qt 5 branch above: no fixed Qt 5 version.
        find_package(Qt5 REQUIRED COMPONENTS Core Gui Widgets Network Test Concurrent)
        set(ZETTY_QT Qt5)
    endif()
endif()
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_path(LIBSSH2_INCLUDE_DIR libssh2.h)
find_library(LIBSSH2_LIBRARY NAMES ssh2 libssh2)
if(NOT LIBSSH2_INCLUDE_DIR OR NOT LIBSSH2_LIBRARY)
    message(FATAL_ERROR "libssh2 development files were not found. Set CMAKE_PREFIX_PATH to the kit that contains libssh2.h and the libssh2 library.")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/Version.h"
    @ONLY
)

set(ZETTY_CORE_SOURCES
    src/core/Models.h
    src/core/QtCompat.h
    src/core/I18n.h
    src/core/I18n.cpp
    src/core/UnixFd.h
    src/core/Result.h
    src/core/Logging.h
    src/core/Logging.cpp
    src/core/Libssh2RaII.h
    src/core/SocketCompat.h
    src/core/PrivateFile.h
    src/core/PrivateFile.cpp
    src/core/ConfigStore.h
    src/core/ConfigStore.cpp
    src/core/ConfigStoreInternal.h
    src/core/ConfigStoreJson.cpp
    src/core/ConfigStoreValidation.cpp
    src/core/SplitTreeModel.h
    src/core/SplitTreeModel.cpp
    src/core/SshEndpointKey.h
    src/core/SshEndpointKey.cpp
    src/core/SshValidation.h
    src/core/SshValidation.cpp
    src/core/ShortcutModel.h
    src/core/ShortcutModel.cpp
    src/core/SshCommandBuilder.h
    src/core/SshCommandBuilder.cpp
    src/core/SshConfigImport.h
    src/core/SshConfigImport.cpp
    src/core/SshConfigResolver.h
    src/core/SshConfigResolver.cpp
    src/core/SshQuickConnect.h
    src/core/SshQuickConnect.cpp
    src/core/SshTunnelManager.h
    src/core/SshTunnelManager.cpp
    src/core/SshConnectionTester.h
    src/core/SshConnectionTester.cpp
    src/core/SshKeyboardInteractive.h
    src/core/SshKeyboardInteractive.cpp
    src/core/SessionLauncher.h
    src/core/SessionLauncher.cpp
    src/core/PtyProcess.h
    src/core/ITerminalTransport.h
    src/core/UnicodeWidth.h
    src/core/UnicodeWidth.cpp
    src/core/TerminalEmulator.h
    src/core/TerminalEmulator.cpp
    src/core/TerminalInputEncoder.h
    src/core/TerminalInputEncoder.cpp
    src/core/TerminalEmulatorParser.cpp
    src/core/TerminalEmulatorScreen.cpp
    src/core/TerminalGlyphCache.h
    src/core/TerminalGlyphCache.cpp
    src/core/TerminalCellTypes.h
    src/core/TerminalCompactCell.h
    src/core/TerminalCompactCell.cpp
    src/core/TerminalTextExtractor.h
    src/core/TerminalTextExtractor.cpp
    src/core/PromptDirectoryParser.h
    src/core/PromptDirectoryParser.cpp
    src/core/TerminalSearch.h
    src/core/TerminalSearch.cpp
    src/core/TerminalLink.h
    src/core/TerminalLink.cpp
    src/core/TerminalSelection.h
    src/core/TerminalSelection.cpp
    src/core/TerminalCommandHistory.h
    src/core/CredentialVault.h
    src/core/CredentialVault.cpp
    src/core/VaultCrypto.h
    src/core/VaultCrypto.cpp
    src/core/CredentialVaultKey.h
    src/core/CredentialVaultKey.cpp
    src/core/UpdateChecker.h
    src/core/UpdateChecker.cpp
    src/core/SshPrompt.h
    src/core/SshDiagnostics.h
    src/core/LocalStage.h
    src/core/BoundedIo.h
    src/core/ByteQueue.h
    src/core/ByteQueue.cpp
    src/core/ProcessRunner.h
    src/core/ProcessRunner.cpp
    src/core/ProfileResolver.h
    src/core/ProfileResolver.cpp
    src/core/DnsResolver.h
    src/core/DnsResolver.cpp
    src/core/TcpConnector.h
    src/core/TcpConnector.cpp
    src/core/ProxyClient.h
    src/core/ProxyClient.cpp
    src/core/ProxyBridge.h
    src/core/ProxyBridge.cpp
    src/core/PosixError.h
    src/core/SecureMemory.h
    src/core/SecretBuffer.h
    src/core/SecretBuffer.cpp
    src/core/SftpTypes.h
    src/core/ProfileGroupTree.h
    src/core/ProfileGroupTree.cpp
    src/core/SftpTreeScanner.h
    src/core/SftpError.h
    src/core/SftpRetryPolicy.h
    src/core/SftpPathUtils.h
    src/core/SftpEntryFormat.h
    src/core/SftpEntryFormat.cpp
    src/core/SftpEntryModel.h
    src/core/SftpEntryModel.cpp
    src/core/SftpOperationState.h
    src/core/SftpOperationState.cpp
    src/core/TempConfigFile.h
    src/core/TempConfigFile.cpp
    src/core/SftpClient.h
    src/core/SftpClientInternal.h
    src/core/SftpClient.cpp
    src/core/Libssh2SftpClient.cpp
    src/core/SystemSftpClient.cpp
    src/core/SystemSftpSupport.h
    src/core/SystemSftpSupport.cpp
    src/core/SftpCopyJob.h
    src/core/SftpCopyJob.cpp
    src/core/SftpDeleteScan.h
    src/core/SftpDeleteScan.cpp
    src/core/SftpDirectoryDownloadScan.h
    src/core/SftpDirectoryDownloadScan.cpp
    src/core/SftpSearchEngine.h
    src/core/SftpSearchEngine.cpp
    src/core/SftpTransferQueue.h
    src/core/SftpTransferQueue.cpp
    src/core/RemoteTempTracker.h
    src/core/RemoteTempTracker.cpp
    src/core/LocalUploadPlanner.h
    src/core/LocalUploadPlanner.cpp
    src/core/SftpTransfer.h
    src/core/KnownHostsStore.h
    src/core/KnownHostsStore.cpp
    src/core/Socks5Protocol.h
    src/core/Socks5Protocol.cpp
    src/core/BuiltinSshBackend.h
    src/core/BuiltinSshInternal.h
    src/core/BuiltinSshBackend.cpp
    src/core/BuiltinSshAuth.cpp
    src/core/BuiltinSshRelay.cpp
    src/core/BuiltinSshTunnel.cpp
    src/core/BuiltinSshSftpOps.cpp
)

add_library(zetty_core STATIC ${ZETTY_CORE_SOURCES})
target_include_directories(zetty_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
        "${LIBSSH2_INCLUDE_DIR}"
)
set(ZETTY_PLATFORM_LIBRARIES)
if(WIN32)
    target_sources(zetty_core PRIVATE src/core/PtyProcessWin.cpp src/core/Wsl.cpp src/core/Wsl.h)
    target_compile_definitions(zetty_core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    if(MSVC)
        target_compile_options(zetty_core PUBLIC /utf-8 /bigobj)
    endif()
    list(APPEND ZETTY_PLATFORM_LIBRARIES ws2_32 advapi32)
else()
    target_sources(zetty_core PRIVATE src/core/PtyProcess.cpp)
    if(NOT APPLE)
        list(APPEND ZETTY_PLATFORM_LIBRARIES util)
    endif()
endif()

target_link_libraries(zetty_core
    PUBLIC
        ${ZETTY_QT}::Core
        ${ZETTY_QT}::Gui
        ${ZETTY_QT}::Network
        ${ZETTY_QT}::Concurrent
        OpenSSL::Crypto
        ${LIBSSH2_LIBRARY}
        Threads::Threads
        ${ZETTY_PLATFORM_LIBRARIES}
)

set(ZETTY_APP_SOURCES
    src/app/AutoReconnectCoordinator.h
    src/app/AutoReconnectCoordinator.cpp
    src/app/ConfigRepository.h
    src/app/ConfigRepository.cpp
    src/app/SshPromptBroker.h
    src/app/SshPromptBroker.cpp
    src/app/TunnelCoordinator.h
    src/app/TunnelCoordinator.cpp
    src/app/ApplicationContext.h
    src/app/ApplicationContext.cpp
)

add_library(zetty_app STATIC ${ZETTY_APP_SOURCES})
target_link_libraries(zetty_app PUBLIC zetty_core)

set(ZETTY_UI_SOURCES
    src/ui/ShortcutUtils.h
    src/ui/Theme.h
    src/ui/Theme.cpp
    src/ui/IconPainter.h
    src/ui/IconPainter.cpp
    src/ui/IconButton.h
    src/ui/IconButton.cpp
    src/ui/FramedWindow.h
    src/ui/FramedWindow.cpp
    src/ui/HomePage.h
    src/ui/HomePage.cpp
    src/ui/ZDialog.h
    src/ui/ZDialog.cpp
    src/ui/LocalFileDrop.h
    src/ui/ZTabBar.h
    src/ui/ZTabBar.cpp
    src/ui/TitleBar.h
    src/ui/TitleBar.cpp
    src/ui/HostTreeDrawer.h
    src/ui/HostTreeDrawer.cpp
    src/ui/HostTreeSidebar.h
    src/ui/HostTreeSidebar.cpp
    src/ui/WorkspaceStatusBar.h
    src/ui/WorkspaceStatusBar.cpp
    src/ui/WindowDragHelper.h
    src/ui/WindowDragHelper.cpp
    src/ui/TerminalView.h
    src/ui/TerminalViewInternal.h
    src/ui/TerminalView.cpp
    src/ui/TerminalViewSearchSelection.cpp
    src/ui/TerminalViewInput.cpp
    src/ui/TerminalViewRender.cpp
    src/ui/TerminalFont.h
    src/ui/TerminalFont.cpp
    src/ui/TerminalFontSet.h
    src/ui/TerminalFontSet.cpp
    src/ui/TerminalPalette.h
    src/ui/TerminalPalette.cpp
    src/ui/TerminalRenderer.h
    src/ui/TerminalRenderer.cpp
    src/ui/TerminalSearchBar.h
    src/ui/TerminalSearchBar.cpp
    src/ui/Pane.h
    src/ui/Pane.cpp
    src/ui/PaneStatusBar.h
    src/ui/PaneStatusBar.cpp
    src/ui/PaneBanner.h
    src/ui/PaneBanner.cpp
    src/ui/SftpEditManager.h
    src/ui/SftpEditManager.cpp
    src/ui/SftpEntryViewProxy.h
    src/ui/SftpEntryViewProxy.cpp
    src/ui/SftpPanel.h
    src/ui/SftpPanelInternal.h
    src/ui/SftpPanel.cpp
    src/ui/SftpPanelNavigation.cpp
    src/ui/SftpPanelView.cpp
    src/ui/SftpPanelUi.cpp
    src/ui/SftpPanelSearch.cpp
    src/ui/SftpPanelTransfers.cpp
    src/ui/SftpPanelActions.cpp
    src/ui/SftpTransferQueueModel.h
    src/ui/SftpTransferQueueModel.cpp
    src/ui/SftpTransferQueueDialog.h
    src/ui/SftpTransferQueueDialog.cpp
    src/ui/TabPage.h
    src/ui/TabPage.cpp
    src/ui/PaneDropOverlay.h
    src/ui/PaneDropOverlay.cpp
    src/ui/SettingsDialog.h
    src/ui/SettingsDialog.cpp
    src/ui/SettingsHostsPages.cpp
    src/ui/SettingsVaultShortcutsPages.cpp
    src/ui/SettingsWidgets.h
    src/ui/SettingsWidgets.cpp
    src/ui/VaultTransactionController.h
    src/ui/VaultTransactionController.cpp
    src/ui/ProfileGroupState.h
    src/ui/ProfileSelectorDialog.h
    src/ui/ProfileSelectorDialog.cpp
    src/ui/Editors.h
    src/ui/Editors.cpp
    src/ui/CredentialPromptService.h
    src/ui/CredentialPromptService.cpp
    src/ui/TunnelDialogs.h
    src/ui/TunnelDialogs.cpp
    src/ui/TemporaryProxyDialog.h
    src/ui/TemporaryProxyDialog.cpp
    src/ui/ProfileEditorForm.ui
    src/ui/JumpHostEditorForm.ui
    src/ui/SettingsAppearancePage.ui
    src/ui/SettingsTerminalPage.ui
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/MainWindowChrome.cpp
    src/ui/MainWindowTabs.cpp
    src/ui/MainWindowSessions.cpp
    src/ui/MainWindowPrompts.cpp
    src/ui/MainWindowHostTree.cpp
)

if(APPLE)
    set(ZETTY_MACOS_BUNDLE_IDENTIFIER "com.zetty.app" CACHE STRING
        "Bundle identifier for the macOS app")
    set(ZETTY_MACOS_MIN_VERSION "" CACHE STRING
        "Minimum macOS version written to Info.plist (empty uses a Qt-dependent default)")
    if(NOT ZETTY_MACOS_MIN_VERSION)
        if(CMAKE_OSX_DEPLOYMENT_TARGET)
            set(ZETTY_MACOS_MIN_VERSION "${CMAKE_OSX_DEPLOYMENT_TARGET}")
        elseif(ZETTY_QT STREQUAL "Qt6")
            # Qt 6.12 officially targets macOS 14.4+; older Qt 6 releases
            # support older systems.  Packagers can override this value.
            if(Qt6_VERSION VERSION_GREATER_EQUAL 6.12)
                set(ZETTY_MACOS_MIN_VERSION "14.4")
            else()
                set(ZETTY_MACOS_MIN_VERSION "11.0")
            endif()
        else()
            set(ZETTY_MACOS_MIN_VERSION "10.13")
        endif()
    endif()
    set(ZETTY_BUNDLE_EXECUTABLE "zetty")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/Info.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
        @ONLY
    )
endif()

# Share the actual pane/layout implementation with UI tests.
# Attach resources.qrc directly to executables so MSVC/MSBuild always links
# qrc_resources.obj (OBJECT + AUTORCC loses the .obj on Visual Studio generators).
add_library(zetty_ui OBJECT ${ZETTY_UI_SOURCES})
target_link_libraries(zetty_ui PUBLIC zetty_app zetty_core ${ZETTY_QT}::Widgets)

add_executable(zetty src/main.cpp resources/resources.qrc)
target_link_libraries(zetty PRIVATE zetty_ui)
target_compile_definitions(zetty PRIVATE ZETTY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

if(APPLE)
    set_source_files_properties(assets/zetty.icns PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(zetty PRIVATE assets/zetty.icns)
    set_target_properties(zetty PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
        MACOSX_BUNDLE_BUNDLE_NAME "zetty"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${ZETTY_MACOS_BUNDLE_IDENTIFIER}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "zetty.icns"
    )
    install(TARGETS zetty BUNDLE DESTINATION . RUNTIME DESTINATION bin)
elseif(WIN32)
    configure_file(assets/zetty.rc.in generated/zetty.rc @ONLY)
    target_sources(zetty PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/zetty.rc")
    set_target_properties(zetty PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        include(InstallRequiredSystemLibraries)
    endif()
    install(TARGETS zetty RUNTIME DESTINATION bin)
else()
    install(TARGETS zetty RUNTIME DESTINATION bin)
    install(FILES assets/zetty.desktop DESTINATION share/applications)
    install(FILES assets/zetty.png DESTINATION share/icons/hicolor/256x256/apps RENAME zetty.png)
    install(FILES assets/zetty.svg DESTINATION share/icons/hicolor/scalable/apps)
endif()
install(FILES README.md docs/ARCHITECTURE.md docs/MACOS.md docs/WINDOWS.md DESTINATION share/doc/zetty)
install(FILES assets/fonts/OFL.txt DESTINATION share/doc/zetty RENAME JetBrainsMono-OFL.txt)
install(FILES assets/fonts/LineAwesome-LICENSE.md DESTINATION share/doc/zetty)
install(FILES assets/icons/tabby/LICENSE DESTINATION share/doc/zetty RENAME Tabby-Icons-LICENSE.txt)

if(ZETTY_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
