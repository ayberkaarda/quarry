foreach(target IN ITEMS sql csv)
  add_executable(fuzz_${target} ${target}.cpp)
  target_link_libraries(fuzz_${target} PRIVATE quarry_engine)
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
  # Runs the examples once, so that a broken target is noticed at once.
  add_test(NAME fuzz_${target} COMMAND fuzz_${target} -runs=0 ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${target})
endforeach()
