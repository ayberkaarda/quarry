find_package(CLI11 CONFIG REQUIRED)

add_executable(quarry main.cpp)
target_link_libraries(quarry PRIVATE quarry_engine CLI11::CLI11)

add_test(NAME cli_version COMMAND quarry --version)
set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^quarry ${PROJECT_VERSION}")
