# cmake/check_pdb.cmake — CTest check that PDB files exist and are non-empty.
#
# Usage (from add_test, MSVC only — other platforms have no PDBs):
#   cmake -DFILES="a.pdb|b.pdb" -P cmake/check_pdb.cmake
# FILES is a '|'-separated list: a ';' would be split into separate
# arguments by add_test, so the script splits on '|' itself.
# Exits non-zero (FATAL_ERROR) when any PDB is missing or empty; prints
# every checked file with its size, so the evidence is in the test log.
if(NOT DEFINED FILES OR FILES STREQUAL "")
  message(FATAL_ERROR "check_pdb.cmake: -DFILES is required")
endif()

string(REPLACE "|" ";" pdb_files "${FILES}")
set(failed FALSE)
foreach(pdb IN LISTS pdb_files)
  if(NOT EXISTS "${pdb}")
    message(STATUS "PDB MISSING: ${pdb}")
    set(failed TRUE)
  else()
    file(SIZE "${pdb}" pdb_size)
    if(pdb_size EQUAL 0)
      message(STATUS "PDB EMPTY (0 bytes): ${pdb}")
      set(failed TRUE)
    else()
      message(STATUS "PDB ok: ${pdb} (${pdb_size} bytes)")
    endif()
  endif()
endforeach()

if(failed)
  message(FATAL_ERROR "check_pdb.cmake: one or more PDB files missing or empty")
endif()
