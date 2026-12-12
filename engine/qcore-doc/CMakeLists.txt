# qcore-doc: undoable command stack (ORDER 55 Part 3 PR 5) and, from ORDER 65
# item 3, the commands over the qcore-project property model.
# Dependency direction: base <- logging <- project <- doc. No storage
# dependency (document/save is PR 6). Portable module: no Win32 paths.
add_library(qcore-doc STATIC
    src/command.cpp
    src/document.cpp
    src/commands.cpp
    src/stack.cpp
)
target_include_directories(qcore-doc PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
qassimz_configure_target(qcore-doc)
target_link_libraries(qcore-doc PUBLIC qcore-base qcore-logging qcore-project qcore-interchange)

# Test seam (audit fix): the allocation-failure hook the two recording
# tests use is declared in stack.hpp and defined in stack.cpp under
# QASSIMZ_TESTING, so shipped builds never see the symbol. Keep the
# define PRIVATE for the same reason qcore-host does.
if(QASSIMZ_BUILD_TESTS)
  target_compile_definitions(qcore-doc PRIVATE QASSIMZ_TESTING)
endif()

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
    find_package(GTest CONFIG REQUIRED)

    add_executable(qcore-doc-tests
        tests/test_doc_stack.cpp
        tests/test_doc_stack_property.cpp
        tests/test_doc_commands.cpp
        tests/test_doc_timeline_edit.cpp
    )
    target_compile_definitions(qcore-doc-tests PRIVATE
        QASSIMZ_INTERCHANGE_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../qcore-interchange/tests/fixtures"
    )
    target_link_libraries(qcore-doc-tests PRIVATE
        qcore-doc
        GTest::gtest
        GTest::gtest_main
    )
    qassimz_configure_test_target(qcore-doc-tests)

    include(GoogleTest)
    gtest_discover_tests(qcore-doc-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

    if(MSVC)
        add_test(NAME qcore-doc-tests-pdb-file-exists
            COMMAND ${CMAKE_COMMAND}
                "-DFILES=$<TARGET_PDB_FILE:qcore-doc-tests>"
                -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
        set_tests_properties(qcore-doc-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    endif()
endif()
