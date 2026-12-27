add_executable(quarry_wasm exports.cpp)
target_link_libraries(quarry_wasm PRIVATE quarry_engine)
# More than 2 GB would need larger numbers for the places in JavaScript.
target_link_options(quarry_wasm PRIVATE
  -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=2GB
  -sSTACK_SIZE=1MB -sFILESYSTEM=0 --no-entry -sINCOMING_MODULE_JS_API=instantiateWasm
  -sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8)
set_target_properties(quarry_wasm PROPERTIES OUTPUT_NAME quarry SUFFIX .mjs)
