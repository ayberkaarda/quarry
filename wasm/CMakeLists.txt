add_executable(quarry_wasm exports.cpp)
target_link_libraries(quarry_wasm PRIVATE quarry_engine)
target_link_options(quarry_wasm PRIVATE
  -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH -sFILESYSTEM=0 --no-entry
  -sEXPORTED_RUNTIME_METHODS=UTF8ToString)
set_target_properties(quarry_wasm PROPERTIES OUTPUT_NAME quarry SUFFIX .mjs)
