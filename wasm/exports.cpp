#include "quarry/version.hpp"

#include <emscripten/emscripten.h>

extern "C" {

EMSCRIPTEN_KEEPALIVE const char* quarry_version() {
    static_assert(quarry::version.data()[quarry::version.size()] == '\0');
    return quarry::version.data();
}
}
