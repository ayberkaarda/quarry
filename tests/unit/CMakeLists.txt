find_package(Catch2 CONFIG REQUIRED)
include(Catch)

add_executable(unit_tests
  api_test.cpp
  budget_test.cpp
  csv_test.cpp
  database_file_test.cpp
  decisions_test.cpp
  encoding_test.cpp
  features_test.cpp
  file_scan_test.cpp
  file_test.cpp
  int128_test.cpp
  kernels_test.cpp
  memory_test.cpp
  optimiser_test.cpp
  parallel_test.cpp
  parser_test.cpp
  partitions_test.cpp
  plan_test.cpp
  random_values.cpp
  rows_test.cpp
  spill_test.cpp
  statistics_test.cpp
  studio_test.cpp
  sums_test.cpp
  syntax_test.cpp
  table_file_test.cpp
  values_test.cpp
  workers_test.cpp
)
target_link_libraries(unit_tests PRIVATE quarry_engine Catch2::Catch2WithMain)
set(example ${CMAKE_CURRENT_SOURCE_DIR}/example.qry)

if(EMSCRIPTEN)
  # Tests that expect an exception of the test library need them switched on.
  target_link_options(unit_tests PRIVATE -sALLOW_MEMORY_GROWTH -sSTACK_SIZE=1MB -sEXIT_RUNTIME=1
                      "SHELL:--embed-file ${example}@/example.qry")
  target_compile_definitions(unit_tests PRIVATE QUARRY_EXAMPLE="/example.qry")
  add_test(NAME unit_tests COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:unit_tests>)
else()
  target_compile_definitions(unit_tests PRIVATE QUARRY_EXAMPLE="${example}")
  catch_discover_tests(unit_tests)
endif()
