if(ZERMINAL_ENABLE_SANITIZERS OR ZERMINAL_ENABLE_TSAN)
    # Sanitizer instrumentation makes the UI event-loop tests noticeably slower.
    set(ZERMINAL_TEST_TIMEOUT 120)
else()
    set(ZERMINAL_TEST_TIMEOUT 30)
endif()

if(WIN32)
    # Native stand-in for ssh/sftp and shell output in UI tests.
    add_executable(test_shell_fixture shell_fixture_win.cpp)
    target_link_libraries(test_shell_fixture PRIVATE ${ZERMINAL_QT}::Core)
endif()

function(zerminal_add_test target)
    if(WIN32 AND target STREQUAL "test_ptyprocess")
        add_executable(${target} test_ptyprocess_win.cpp)
    else()
        add_executable(${target} ${target}.cpp)
    endif()
    if(ARGV1 STREQUAL "UI")
        # zerminal_ui already links zerminal_core publicly.
        target_link_libraries(${target} PRIVATE zerminal_ui ${ZERMINAL_QT}::Test)
    else()
        target_link_libraries(${target} PRIVATE zerminal_core ${ZERMINAL_QT}::Test)
    endif()
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_LOGGING_TO_CONSOLE=1;QT_FORCE_STDERR_LOGGING=1")
    if(WIN32)
        set_property(TEST ${target} APPEND PROPERTY ENVIRONMENT "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
        if(target MATCHES "^test_(homepage|splitpane|architecture|terminaltab)$")
            add_dependencies(${target} test_shell_fixture)
        endif()
    endif()
endfunction()

zerminal_add_test(test_configstore)
zerminal_add_test(test_proxyclient)
zerminal_add_test(test_sshcommandbuilder)
zerminal_add_test(test_sshconfigimport)
zerminal_add_test(test_sshkeyboardinteractive)
zerminal_add_test(test_terminalemulator)
zerminal_add_test(test_ptyprocess)
zerminal_add_test(test_credentialvault)
zerminal_add_test(test_updatechecker)
zerminal_add_test(test_sessionlauncher)
zerminal_add_test(test_sftpclient)
zerminal_add_test(test_shortcuts)

if(UNIX)
    # These suites use a POSIX sshd, Unix sockets and /bin/sh SFTP fixtures.
    zerminal_add_test(test_builtinssh_integration)
    set_tests_properties(test_builtinssh_integration PROPERTIES
        SKIP_REGULAR_EXPRESSION "SKIP +: TestBuiltinSshIntegration::initTestCase")
    zerminal_add_test(test_sftpsearch UI)
    set_tests_properties(test_sftpsearch PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})
endif()

zerminal_add_test(test_splitpane UI)
set_tests_properties(test_splitpane test_ptyprocess PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_homepage UI)
set_tests_properties(test_homepage PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_tabmenu UI)
set_tests_properties(test_tabmenu PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_shortcutbindings UI)
set_tests_properties(test_shortcutbindings PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_profileeditor UI)
set_tests_properties(test_profileeditor PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_closeconfirm UI)
set_tests_properties(test_closeconfirm PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_sftpedit UI)
set_tests_properties(test_sftpedit PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_sftpdragdrop UI)
set_tests_properties(test_sftpdragdrop PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_terminaltab UI)
set_tests_properties(test_terminaltab PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})

zerminal_add_test(test_sshtester)

zerminal_add_test(test_architecture)
target_link_libraries(test_architecture PRIVATE zerminal_app)

zerminal_add_test(test_zdialog UI)
set_tests_properties(test_zdialog PROPERTIES TIMEOUT ${ZERMINAL_TEST_TIMEOUT})
