# verify_arabic_crash.cmake — CTest wrapper for the Arabic dump-path
# crash test (v0.2.1). Runs qcore-crash-test with --arabic-subdir
# (the subprocess dies with 0xC0000005 by design, so its exit code is
# NOT the assertion) and verifies the artifacts it produced:
#   * a *.dmp with MDMP magic inside the Arabic-named subdirectory
#   * a *.json report there containing "dump_written": true
# Usage: cmake -DEXE=<qcore-crash-test> -DWORKDIR=<dir> -P verify_arabic_crash.cmake

if(NOT DEFINED EXE OR NOT DEFINED WORKDIR)
  message(FATAL_ERROR "verify_arabic_crash.cmake needs -DEXE and -DWORKDIR")
endif()

file(REMOVE_RECURSE "${WORKDIR}")
file(MAKE_DIRECTORY "${WORKDIR}")

execute_process(
  COMMAND "${EXE}" "${WORKDIR}" --arabic-subdir
  RESULT_VARIABLE crash_result
  OUTPUT_VARIABLE crash_output
  ERROR_VARIABLE crash_error)
message(STATUS "crash-test exit (expected: the crash itself): ${crash_result}")
message(STATUS "crash-test stdout: ${crash_output}")

file(GLOB_RECURSE dumps "${WORKDIR}/*.dmp")
if(NOT dumps)
  message(FATAL_ERROR "no .dmp produced under the Arabic dump directory")
endif()
list(GET dumps 0 dump_file)
file(SIZE "${dump_file}" dump_size)
# HEX read: plain file(READ ... LIMIT 4) returns "MDMP\n" (CMake
# appends a newline), which made this check fail on valid dumps in
# CI runs #66/#67 even though dump_error was 0 and the dump was
# well-formed. Compare the raw bytes instead.
file(READ "${dump_file}" magic_hex LIMIT 4 HEX)
message(STATUS "dump: ${dump_file} size=${dump_size} magic_hex='${magic_hex}'")
if(dump_size LESS_EQUAL 1024)
  message(FATAL_ERROR "dump is suspiciously small (${dump_size} bytes): ${dump_file}")
endif()
if(NOT magic_hex STREQUAL "4d444d50")
  # Print the report's dump_error (if a report exists) so the failure
  # says WHY MiniDumpWriteDump failed, not just that it did.
  file(GLOB_RECURSE diag_reports "${WORKDIR}/*.json")
  if(diag_reports)
    list(GET diag_reports 0 diag_report)
    file(READ "${diag_report}" diag_text)
    string(REGEX MATCH "\"dump_error\": [0-9]+" dump_error_match "${diag_text}")
    message(STATUS "report dump_error: ${dump_error_match} (${diag_report})")
  endif()
  message(FATAL_ERROR "dump does not start with MDMP magic: ${dump_file}")
endif()
message(STATUS "dump OK: ${dump_file}")

file(GLOB_RECURSE reports "${WORKDIR}/*.json")
if(NOT reports)
  message(FATAL_ERROR "no .json report produced under the Arabic dump directory")
endif()
list(GET reports 0 report_file)
file(READ "${report_file}" report_text)
string(FIND "${report_text}" "\"dump_written\": true" dump_written_pos)
if(dump_written_pos EQUAL -1)
  message(FATAL_ERROR "report does not contain dump_written=true: ${report_file}")
endif()
string(FIND "${report_text}" "C0000005" code_pos)
if(code_pos EQUAL -1)
  message(FATAL_ERROR "report does not contain exception_code C0000005: ${report_file}")
endif()
message(STATUS "report OK: ${report_file}")
message(STATUS "arabic crash-path test PASSED")
