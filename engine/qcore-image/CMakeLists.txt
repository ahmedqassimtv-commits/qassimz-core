# engine/qcore-image — pixel formats, colour management, portable ICC reader
# (ORDER 55 Part 2, PR 1) + layered document model and image format codecs
# (ORDER 56). Portable C++20; pinned zlib is the single permitted dependency.
find_package(ZLIB REQUIRED)

add_library(qcore-image STATIC
  src/colour.cpp
  src/decode.cpp
  src/detail/zip_util.cpp
  src/detail/zlib_util.cpp
  src/document.cpp
  src/identify.cpp
  src/jpeg.cpp
  src/kra_xcf.cpp
  src/ora_pdn.cpp
  src/pdf.cpp
  src/pixel.cpp
  src/png.cpp
  src/psd.cpp
  src/svg.cpp
  src/tiff.cpp
  src/webp.cpp
  src/webp_vp8.cpp
  src/webp_vp8l.cpp
)

target_include_directories(qcore-image PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-image)

target_link_libraries(qcore-image PUBLIC
  qcore-base
  qcore-logging
)
target_link_libraries(qcore-image PRIVATE
  ZLIB::ZLIB
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-image-tests
    tests/fuzz_icc_profile.cpp
    tests/test_image_colour.cpp
    tests/test_image_corpus.cpp
    tests/test_image_decode.cpp
    tests/test_image_webp.cpp
    tests/test_image_webp_reference.cpp
    tests/test_image_document.cpp
    tests/test_image_icc.cpp
    tests/test_image_identify.cpp
    tests/test_image_jpeg.cpp
    tests/test_image_kra_xcf.cpp
    tests/test_image_ora_pdn.cpp
    tests/test_image_pdf.cpp
    tests/test_image_pixel.cpp
    tests/test_image_png.cpp
    tests/test_image_psd.cpp
    tests/test_image_svg.cpp
    tests/test_image_tiff.cpp
  )
  target_link_libraries(qcore-image-tests PRIVATE
    qcore-image
    ZLIB::ZLIB
    GTest::gtest
    GTest::gtest_main
  )
  target_compile_definitions(qcore-image-tests PRIVATE
    QASSIMZ_IMAGE_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    QASSIMZ_IMAGE_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/corpus"
  )
  qassimz_configure_test_target(qcore-image-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-image-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-image-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-image-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-image-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()

if(WIN32 AND QASSIMZ_BUILD_TESTS)
    target_sources(qcore-image-tests PRIVATE tests/win32/test_image_wic.cpp)
    target_link_libraries(qcore-image-tests PRIVATE ole32 windowscodecs)
endif()
