configure_file(api/version.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/generated/quarry/version.hpp @ONLY)

add_library(quarry_engine STATIC
  common/int128.cpp
  sql/lexer.cpp
  sql/parser.cpp
  sql/print.cpp
)
target_link_libraries(quarry_engine PUBLIC quarry_options)
target_include_directories(quarry_engine PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/generated)
