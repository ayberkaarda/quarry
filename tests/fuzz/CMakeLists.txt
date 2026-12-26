foreach(target IN ITEMS sql csv table)
  add_executable(fuzz_${target} ${target}.cpp)
  target_link_libraries(fuzz_${target} PRIVATE quarry_engine)
  # The libFuzzer in the packages for Ubuntu was compiled with libstdc++. The driver
  # would turn -lstdc++ into libc++, so the option goes directly to the linker.
  target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer LINKER:--as-needed,-lstdc++)
  # Runs the examples once, so that a broken target is noticed at once.
  add_test(NAME fuzz_${target} COMMAND fuzz_${target} -runs=0 ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${target})
endforeach()
