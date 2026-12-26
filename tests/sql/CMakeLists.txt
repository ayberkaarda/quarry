find_package(Catch2 CONFIG REQUIRED)

add_executable(sql_tests sql_test.cpp)
target_link_libraries(sql_tests PRIVATE quarry_engine Catch2::Catch2WithMain)
target_compile_definitions(sql_tests PRIVATE QUARRY_SQL_TESTS="${CMAKE_CURRENT_SOURCE_DIR}")

if(EMSCRIPTEN)
  target_link_options(sql_tests PRIVATE -sALLOW_MEMORY_GROWTH -sSTACK_SIZE=1MB -sEXIT_RUNTIME=1 -sNODERAWFS=1)
  add_test(NAME sql_tests COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:sql_tests>)
else()
  add_test(NAME sql_tests COMMAND sql_tests)
endif()
