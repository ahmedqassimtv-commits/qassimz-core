# verify_secret_leak_dump.cmake — CTest wrapper for the Phase 05 PR 2
# crash-dump secret-leak canary (Instinct amendment 4).
#
# Runs qcore-security-secret-canary (which dies deliberately with 0xC0000005
# while heap-backed secret_buffer instances hold the 31-byte canary), then
# verifies:
#   1. A valid .dmp (>1024 bytes, MDMP magic 4d444d50) and .json
#      ("dump_written": true, C0000005) were produced.
#   2. Zero occurrences of the 31-byte canary sequence appear anywhere in the
#      raw .dmp binary (HEX scan) OR in the .json crash report.
# Usage: cmake -DEXE=<probe> -DWORKDIR=<dir> -P verify_secret_leak_dump.cmake

if(NOT DEFINED EXE OR NOT DEFINED WORKDIR)
  message(FATAL_ERROR "verify_secret_leak_dump.cmake needs -DEXE and -DWORKDIR")
endif()

set(CANARY_ASCII "QASSIMZ-CANARY-9F4A7C2E1B8D6035")
set(CANARY_HEX "51415353494d5a2d43414e4152592d39463441374332453142384436303335")

file(REMOVE_RECURSE "${WORKDIR}")
file(MAKE_DIRECTORY "${WORKDIR}")

execute_process(
  COMMAND "${EXE}" "${WORKDIR}"
  RESULT_VARIABLE crash_result
  OUTPUT_VARIABLE crash_output
  ERROR_VARIABLE crash_error)
message(STATUS "secret-canary exit (expected crash 0xC0000005): ${crash_result}")
if(crash_error)
  message(STATUS "secret-canary stderr: ${crash_error}")
endif()

file(GLOB_RECURSE dumps "${WORKDIR}/*.dmp")
if(NOT dumps)
  message(FATAL_ERROR "no .dmp produced by secret-canary probe")
endif()
list(GET dumps 0 dump_file)
file(SIZE "${dump_file}" dump_size)
file(READ "${dump_file}" magic_hex LIMIT 4 HEX)
message(STATUS "dump: ${dump_file} size=${dump_size} magic_hex='${magic_hex}'")
if(dump_size LESS_EQUAL 1024)
  message(FATAL_ERROR "dump is too small (${dump_size} bytes): ${dump_file}")
endif()
if(NOT magic_hex STREQUAL "4d444d50")
  message(FATAL_ERROR "dump does not start with MDMP magic: ${dump_file}")
endif()

# Full binary scan of the .dmp file in lowercase HEX for the 31-byte canary.
file(READ "${dump_file}" dump_hex HEX)
string(TOLOWER "${dump_hex}" dump_hex_lower)
string(FIND "${dump_hex_lower}" "${CANARY_HEX}" dump_leak_pos)
if(NOT dump_leak_pos EQUAL -1)
  message(FATAL_ERROR
    "SECRET LEAK DETECTED: canary byte sequence found inside ${dump_file} at hex offset ${dump_leak_pos}")
endif()
message(STATUS "dump binary canary scan CLEAN (0 matches in ${dump_size} bytes)")

file(GLOB_RECURSE reports "${WORKDIR}/*.json")
if(NOT reports)
  message(FATAL_ERROR "no .json report produced by secret-canary probe")
endif()
list(GET reports 0 report_file)
file(READ "${report_file}" report_text)
string(FIND "${report_text}" "\"dump_written\": true" dump_written_pos)
if(dump_written_pos EQUAL -1)
  message(FATAL_ERROR "report does not contain dump_written=true: ${report_file}")
endif()
string(FIND "${report_text}" "C0000005" code_pos)
if(code_pos EQUAL -1)
  message(FATAL_ERROR "report does not contain C0000005: ${report_file}")
endif()
string(FIND "${report_text}" "${CANARY_ASCII}" json_leak_pos)
if(NOT json_leak_pos EQUAL -1)
  message(FATAL_ERROR
    "SECRET LEAK DETECTED: canary ASCII string found inside ${report_file}")
endif()
message(STATUS "report JSON canary scan CLEAN (${report_file})")
message(STATUS "secret-leak crash-dump canary test PASSED")
