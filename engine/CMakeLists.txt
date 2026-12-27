configure_file(api/version.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/generated/quarry/version.hpp @ONLY)

add_library(quarry_engine STATIC
  api/database.cpp
  api/plan_json.cpp
  api/sample.cpp
  api/storage_report.cpp
  api/studio.cpp
  bind/binder.cpp
  bind/describe.cpp
  bind/expression.cpp
  bind/plan.cpp
  bind/scope.cpp
  bind/unnest.cpp
  common/column.cpp
  common/int128.cpp
  common/text.cpp
  common/types.cpp
  common/vector.cpp
  common/workers.cpp
  exec/aggregates.cpp
  exec/cast.cpp
  exec/collect.cpp
  exec/evaluate.cpp
  exec/execute.cpp
  exec/file_scan.cpp
  exec/group_by.cpp
  exec/join.cpp
  exec/limit.cpp
  exec/memory.cpp
  exec/partitions.cpp
  exec/pipeline.cpp
  exec/rows.cpp
  exec/sort.cpp
  exec/spill_pool.cpp
  exec/text_functions.cpp
  exec/trace.cpp
  exec/zones.cpp
  opt/estimate.cpp
  opt/failure.cpp
  opt/fold.cpp
  opt/join_graph.cpp
  opt/join_order.cpp
  opt/optimiser.cpp
  opt/rewrite.cpp
  sql/lexer.cpp
  sql/parser.cpp
  sql/print.cpp
  sql/syntax.cpp
  storage/catalogue.cpp
  storage/checksum.cpp
  storage/csv.cpp
  storage/csv_reader.cpp
  storage/encoding.cpp
  storage/file.cpp
  storage/spill.cpp
  storage/statistics.cpp
  storage/system_file.cpp
  storage/table_reader.cpp
  storage/table_writer.cpp
)
target_link_libraries(quarry_engine PUBLIC quarry_options)
if(NOT EMSCRIPTEN)
  find_package(Threads REQUIRED)
  target_link_libraries(quarry_engine PUBLIC Threads::Threads)
endif()
target_include_directories(quarry_engine PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/generated)
