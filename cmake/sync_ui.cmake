# D-16: sync a UI source directory into a build output directory.
# Run as: cmake -DSRC=<src> -DDST=<dst> -P sync_ui.cmake
# Copies changed files and removes output files whose source no
# longer exists, so the shipped UI can never silently differ from
# the source (the old POST_BUILD copy_directory did neither).

if(NOT DEFINED SRC OR NOT DEFINED DST)
  message(FATAL_ERROR "sync_ui.cmake needs -DSRC and -DDST")
endif()

file(GLOB_RECURSE _src_files RELATIVE "${SRC}" "${SRC}/*")
file(GLOB_RECURSE _dst_files RELATIVE "${DST}" "${DST}/*")

foreach(_rel IN LISTS _src_files)
  get_filename_component(_dir "${DST}/${_rel}" DIRECTORY)
  file(MAKE_DIRECTORY "${_dir}")
  file(COPY_FILE "${SRC}/${_rel}" "${DST}/${_rel}"
    ONLY_IF_DIFFERENT)
endforeach()

foreach(_rel IN LISTS _dst_files)
  list(FIND _src_files "${_rel}" _found)
  if(_found EQUAL -1)
    file(REMOVE "${DST}/${_rel}")
  endif()
endforeach()
