find_package(CLI11 CONFIG REQUIRED)

add_executable(quarry interrupt.cpp main.cpp output.cpp shell.cpp)
target_link_libraries(quarry PRIVATE quarry_engine CLI11::CLI11)

add_test(NAME cli_version COMMAND quarry --version)
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^quarry ${PROJECT_VERSION}")

set(plays ${PROJECT_SOURCE_DIR}/tests/cli/plays.csv)
# The test names the type, because the wrong day would make the column a VARCHAR.
set(load load ${plays} --type day=DATE)

add_test(NAME cli_query COMMAND quarry --format csv -c "select 1 as a, 'x' as b union all select 2, null")
set_tests_properties(cli_query PROPERTIES PASS_REGULAR_EXPRESSION "^a,b\n1,x\n2,\n$")
add_test(NAME cli_error COMMAND quarry -c "select 2147483647 + 1")
set_tests_properties(cli_error PROPERTIES PASS_REGULAR_EXPRESSION "overflow: 2147483647 \\+ 1 does not fit in INTEGER")
add_test(NAME cli_error_code COMMAND quarry -c "select a")
set_tests_properties(cli_error_code PROPERTIES WILL_FAIL ON)
add_test(NAME cli_bad_rows COMMAND quarry ${load})
set_tests_properties(cli_bad_rows PROPERTIES PASS_REGULAR_EXPRESSION
                     "line 4, column day: October has 31 days.*1 of 3 rows do not fit, and nothing was loaded")
add_test(NAME cli_bad_rows_code COMMAND quarry ${load})
set_tests_properties(cli_bad_rows_code PROPERTIES WILL_FAIL ON)
add_test(NAME cli_skip_bad COMMAND quarry --format json ${load} --skip-bad -c "select sum(plays) as plays from plays")
set_tests_properties(cli_skip_bad PROPERTIES PASS_REGULAR_EXPRESSION
                     "2 rows in table plays, 1 left out.*DECIMAL\\(38,0\\)\"}\\],\"rows\":\\[\n\\[12\\]")
add_test(NAME cli_bad_type COMMAND quarry load ${plays} --type "day=DECIMAL(15,4")
set_tests_properties(cli_bad_type PROPERTIES PASS_REGULAR_EXPRESSION
                     "syntax error: --type day=DECIMAL\\(15,4: expected")
add_test(NAME cli_open_quote COMMAND quarry load ${PROJECT_SOURCE_DIR}/tests/cli/open.csv --skip-bad)
set_tests_properties(cli_open_quote PROPERTIES PASS_REGULAR_EXPRESSION
                     "damaged file: the quote that is opened in line 3 is never closed")
add_test(NAME cli_open_quote_code COMMAND quarry load ${PROJECT_SOURCE_DIR}/tests/cli/open.csv --skip-bad)
set_tests_properties(cli_open_quote_code PROPERTIES WILL_FAIL ON)

# Threads and memory.
set(numbers "create table t as select 1 as x union all select 2 union all select 3$<SEMICOLON>")
add_test(NAME cli_threads COMMAND quarry --format csv --threads 3 --morsel-rows 1 --memory 100KB
                                  -c "${numbers} select x, count(*) as n from t group by x order by x")
set_tests_properties(cli_threads PROPERTIES PASS_REGULAR_EXPRESSION "x,n\n1,1\n2,1\n3,1\n$")
add_test(NAME cli_little_memory COMMAND quarry --memory 100B
                                        -c "${numbers} select x, 'a text of some length' || x as s from t order by s")
set_tests_properties(cli_little_memory PROPERTIES PASS_REGULAR_EXPRESSION "ORDER BY needs [0-9,]+ bytes")
add_test(NAME cli_no_threads COMMAND quarry --threads 0 -c "select 1")
set_tests_properties(cli_no_threads PROPERTIES WILL_FAIL ON)
add_test(NAME cli_no_spill_folder COMMAND quarry --spill-folder does/not/exist -c "select 1")
set_tests_properties(cli_no_spill_folder PROPERTIES WILL_FAIL ON)

# The order of the joins and what the optimiser says about it.
set(joins "create table a as select 1 as x$<SEMICOLON> create table b as select 1 as x$<SEMICOLON> create table c as select 1 as x$<SEMICOLON>")
set(joined "select count(*) from a, b, c where a.x = b.x and b.x = c.x")
add_test(NAME cli_order COMMAND quarry --order "(c (b a))" -c "${joins} explain (orders) ${joined}")
set_tests_properties(cli_order PROPERTIES PASS_REGULAR_EXPRESSION "\\(c ⋈ \\(b ⋈ a\\)\\) .*It was asked for")
add_test(NAME cli_wrong_order COMMAND quarry --order "(a c)" -c "${joins} ${joined}")
set_tests_properties(cli_wrong_order PROPERTIES PASS_REGULAR_EXPRESSION "no joins of this query have exactly the tables of")
add_test(NAME cli_order_without_rule COMMAND quarry --order "(b a)" --without join-order -c "select 1")
set_tests_properties(cli_order_without_rule PROPERTIES PASS_REGULAR_EXPRESSION
                     "the order \\(b a\\) was asked for, but the rule join-order is off")
add_test(NAME cli_plan_json COMMAND quarry --without fold-constants -c "explain (format json) select 1 + 1")
set_tests_properties(cli_plan_json PROPERTIES PASS_REGULAR_EXPRESSION "^{\"version\":4,.*\"disabledRules\":\\[\"fold-constants\"\\]")
add_test(NAME cli_unknown_rule COMMAND quarry --without nothing -c "select 1")
set_tests_properties(cli_unknown_rule PROPERTIES WILL_FAIL ON)

# The shell reads these files from its standard input.
set(shell -DQUARRY=$<TARGET_FILE:quarry>)
set(files ${PROJECT_SOURCE_DIR}/tests/cli)
add_test(NAME cli_shell_bytes
         COMMAND ${CMAKE_COMMAND} ${shell} -DINPUT=${files}/bytes.sql -DOUTPUT=bytes.out -DEXPECTED=${files}/bytes.csv
                 -P ${files}/shell.cmake)
add_test(NAME cli_shell_not_utf8
         COMMAND ${CMAKE_COMMAND} ${shell} -DINPUT=${files}/invalid.sql -DOUTPUT=invalid.out "-DPROBLEM=line 1: SELECT 'open \\xff"
                 -P ${files}/shell.cmake)
add_test(NAME cli_shell_order
         COMMAND ${CMAKE_COMMAND} ${shell} -DINPUT=${files}/order.sql -DOUTPUT=order.out -DEXPECTED=${files}/order.csv
                 -P ${files}/shell.cmake)

add_test(NAME cli_file COMMAND ${CMAKE_COMMAND} ${shell} -DPLAYS=${plays} -P ${files}/file.cmake)
