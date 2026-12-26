# Tables in a file, from one run of the program to the next:
# cmake -DQUARRY=... -DPLAYS=plays.csv -P file.cmake
set(file file_test.qry)
set(commands file_test.sql)
file(REMOVE ${file})

# Fails unless the program has ended with this code and has said something that matches.
macro(check code pattern)
  if(NOT actual EQUAL ${code} OR NOT "${output}${errors}" MATCHES "${pattern}")
    message(FATAL_ERROR "the exit code is ${actual} and not ${code}, or this is missing: ${pattern}\n"
                        "${output}${errors}")
  endif()
endmacro()
function(expect code pattern)
  execute_process(COMMAND ${QUARRY} --format csv ${ARGN} OUTPUT_VARIABLE output ERROR_VARIABLE errors
                  RESULT_VARIABLE actual)
  check(${code} "${pattern}")
endfunction()
# The same with lines for the shell.
function(expect_shell code pattern)
  execute_process(COMMAND ${QUARRY} ${file} --format csv INPUT_FILE ${commands} OUTPUT_VARIABLE output
                  ERROR_VARIABLE errors RESULT_VARIABLE actual)
  check(${code} "${pattern}")
endfunction()

expect(1 "there is no table plays" ${file} -c "select 1 from plays")
if(EXISTS ${file})
  message(FATAL_ERROR "a query has created a file")
endif()
expect(0 "2 rows in table plays" ${file} load ${PLAYS} --type day=DATE --skip-bad)
expect(0 "\n12,1\n" ${file} -c "select sum(plays), count(plays) from plays")
expect(1 "there is a table plays already" ${file} load ${PLAYS})
expect(1 "is no .qry file" ${PLAYS} -c "select 1")

# What worked before an error is saved.
file(WRITE ${commands} "create table a as select 1 as x; select x / 0 from a;\n")
expect_shell(1 "division by zero")
expect(0 "\n1\n" ${file} -c "select x from a")

file(WRITE ${commands} ".columns plays\n.check\ndrop table a;\n.save ${file}\n")
expect_shell(1 "\nday,DATE,.*no damage was found.*table a dropped.*exists already")
expect(1 "there is no table a" ${file} -c "select x from a")
file(REMOVE ${file} ${commands})
