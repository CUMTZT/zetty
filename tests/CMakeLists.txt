if(ZETTY_ENABLE_SANITIZERS OR ZETTY_ENABLE_TSAN)
    # Sanitizer instrumentation makes the UI event-loop tests noticeably slower.
    set(ZETTY_TEST_TIMEOUT 120)
else()
    set(ZETTY_TEST_TIMEOUT 30)
endif()

if(WIN32)
    # Native stand-in for ssh/sftp and shell output in UI tests.
    add_executable(test_shell_fixture shell_fixture_win.cpp)
    target_link_libraries(test_shell_fixture PRIVATE ${ZETTY_QT}::Core)
endif()

function(zetty_add_test target)
    if(WIN32 AND target STREQUAL "test_ptyprocess")
        add_executable(${target} test_ptyprocess_win.cpp)
    elseif(ARGV1 STREQUAL "UI")
        add_executable(${target} ${target}.cpp "${CMAKE_SOURCE_DIR}/resources/resources.qrc")
    else()
        add_executable(${target} ${target}.cpp)
    endif()
    if(ARGV1 STREQUAL "UI")
        # zetty_ui already links zetty_core publicly.
        target_link_libraries(${target} PRIVATE zetty_ui ${ZETTY_QT}::Test)
    else()
        target_link_libraries(${target} PRIVATE zetty_core ${ZETTY_QT}::Test)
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

zetty_add_test(test_configstore)
zetty_add_test(test_proxyclient)
zetty_add_test(test_sshcommandbuilder)
zetty_add_test(test_sshconfigimport)
zetty_add_test(test_sshkeyboardinteractive)
zetty_add_test(test_terminalemulator)
zetty_add_test(test_ptyprocess)
zetty_add_test(test_credentialvault)
zetty_add_test(test_updatechecker)
zetty_add_test(test_sessionlauncher)
zetty_add_test(test_sftpclient)
zetty_add_test(test_shortcuts)

if(UNIX)
    # These suites use a POSIX sshd, Unix sockets and /bin/sh SFTP fixtures.
    zetty_add_test(test_builtinssh_integration)
    set_tests_properties(test_builtinssh_integration PROPERTIES
        SKIP_REGULAR_EXPRESSION "SKIP +: TestBuiltinSshIntegration::initTestCase")
    zetty_add_test(test_sftpsearch UI)
    set_tests_properties(test_sftpsearch PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})
endif()

zetty_add_test(test_splitpane UI)
set_tests_properties(test_splitpane test_ptyprocess PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_homepage UI)
set_tests_properties(test_homepage PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_tabmenu UI)
set_tests_properties(test_tabmenu PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_shortcutbindings UI)
set_tests_properties(test_shortcutbindings PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_profileeditor UI)
set_tests_properties(test_profileeditor PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_closeconfirm UI)
set_tests_properties(test_closeconfirm PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_sftpedit UI)
set_tests_properties(test_sftpedit PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_sftpdragdrop UI)
set_tests_properties(test_sftpdragdrop PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_terminaltab UI)
set_tests_properties(test_terminaltab PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})

zetty_add_test(test_sshtester)

zetty_add_test(test_architecture)
target_link_libraries(test_architecture PRIVATE zetty_app)

zetty_add_test(test_zdialog UI)
set_tests_properties(test_zdialog PROPERTIES TIMEOUT ${ZETTY_TEST_TIMEOUT})
