# level_rework, built against a Kyubu checkout: cmake -S <kyubu> -B build -DKYUBU_MODS=<this folder> (README.md).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "Build this mod through a Kyubu checkout: cmake -S <kyubu> -B build -DKYUBU_MODS=${CMAKE_CURRENT_SOURCE_DIR}")
endif()
kyubu_native_mod(gameplay-mods ${CMAKE_CURRENT_SOURCE_DIR} level_rework level_rework/src/main.cpp)

# The formula test: levels.hpp has no game access, so this is a plain executable (ctest name level_rework_tests).
if(KYUBU_BUILD_TESTS)
  add_executable(level_rework_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_levels.cpp)
  target_include_directories(level_rework_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/level_rework/src ${TP}/doctest)
  target_link_libraries(level_rework_tests PRIVATE ${KYUBU_STATIC_LINK})
  # The float32 emulation of the game's arithmetic needs SSE: x87's extended precision hides the rounding the
  # test is about. The test asserts FLT_EVAL_METHOD == 0. MSVC's x86 default is SSE2.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(level_rework_tests PRIVATE -msse2 -mfpmath=sse -ffp-contract=off)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(level_rework_tests PRIVATE -msse2 -ffp-contract=off)
  endif()
  add_test(NAME level_rework_tests COMMAND level_rework_tests)
endif()
