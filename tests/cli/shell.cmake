# Runs a file through the shell and compares the output byte by byte, or looks for an error:
# cmake -DQUARRY=... -DINPUT=... -DOUTPUT=... -DEXPECTED=... -P shell.cmake
# cmake -DQUARRY=... -DINPUT=... -DOUTPUT=... -DPROBLEM=... -P shell.cmake
execute_process(COMMAND ${QUARRY} --format csv INPUT_FILE ${INPUT} OUTPUT_FILE ${OUTPUT}
                ERROR_VARIABLE errors RESULT_VARIABLE code)
if(DEFINED PROBLEM)
  string(FIND "${errors}" "${PROBLEM}" place)
  if(NOT code EQUAL 1 OR place EQUAL -1)
    message(FATAL_ERROR "the exit code is ${code}, and the errors are:\n${errors}")
  endif()
  return()
endif()
if(NOT code EQUAL 0)
  message(FATAL_ERROR "the exit code is ${code}:\n${errors}")
endif()
file(READ ${OUTPUT} actual HEX)
file(READ ${EXPECTED} expected HEX)
if(NOT actual STREQUAL expected)
  message(FATAL_ERROR "the output has other bytes:\n${actual}\ninstead of\n${expected}")
endif()
