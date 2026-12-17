function(zerminal_add_test target)
    add_executable(${target} ${target}.cpp)
    target_link_libraries(${target} PRIVATE zerminal_core ${ZERMINAL_QT}::Test)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endfunction()

zerminal_add_test(test_configstore)
zerminal_add_test(test_sshcommandbuilder)
zerminal_add_test(test_sshconfigimport)
zerminal_add_test(test_sshkeyboardinteractive)
zerminal_add_test(test_terminalemulator)
zerminal_add_test(test_ptyprocess)
zerminal_add_test(test_credentialvault)
zerminal_add_test(test_builtinssh_integration)
zerminal_add_test(test_sessionlauncher)
zerminal_add_test(test_sftpclient)
zerminal_add_test(test_shortcuts)

# Qt Test exits successfully even if the whole suite was skipped in initTestCase.
set_tests_properties(test_builtinssh_integration PROPERTIES
    SKIP_REGULAR_EXPRESSION "SKIP +: TestBuiltinSshIntegration::initTestCase")

zerminal_add_test(test_splitpane)
target_link_libraries(test_splitpane PRIVATE zerminal_ui)
set_tests_properties(test_splitpane test_ptyprocess PROPERTIES TIMEOUT 30)

zerminal_add_test(test_homepage)
target_link_libraries(test_homepage PRIVATE zerminal_ui)
set_tests_properties(test_homepage PROPERTIES TIMEOUT 30)

zerminal_add_test(test_tabmenu)
target_link_libraries(test_tabmenu PRIVATE zerminal_ui)
set_tests_properties(test_tabmenu PROPERTIES TIMEOUT 30)

zerminal_add_test(test_shortcutbindings)
target_link_libraries(test_shortcutbindings PRIVATE zerminal_ui)
set_tests_properties(test_shortcutbindings PROPERTIES TIMEOUT 30)

zerminal_add_test(test_profileeditor)
target_link_libraries(test_profileeditor PRIVATE zerminal_ui)
set_tests_properties(test_profileeditor PROPERTIES TIMEOUT 30)

zerminal_add_test(test_closeconfirm)
target_link_libraries(test_closeconfirm PRIVATE zerminal_ui)
set_tests_properties(test_closeconfirm PROPERTIES TIMEOUT 30)

zerminal_add_test(test_sftpsearch)
target_link_libraries(test_sftpsearch PRIVATE zerminal_ui)
set_tests_properties(test_sftpsearch PROPERTIES TIMEOUT 30)

zerminal_add_test(test_sftpdragdrop)
target_link_libraries(test_sftpdragdrop PRIVATE zerminal_ui)
set_tests_properties(test_sftpdragdrop PROPERTIES TIMEOUT 30)

zerminal_add_test(test_terminaltab)
target_link_libraries(test_terminaltab PRIVATE zerminal_ui)
set_tests_properties(test_terminaltab PROPERTIES TIMEOUT 30)

zerminal_add_test(test_sshtester)

zerminal_add_test(test_zdialog)
target_link_libraries(test_zdialog PRIVATE zerminal_ui)
set_tests_properties(test_zdialog PROPERTIES TIMEOUT 30)
