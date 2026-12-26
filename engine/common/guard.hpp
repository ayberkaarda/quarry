#pragma once

#include "engine/common/error.hpp"

#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace quarry {

/// Calls a function that gives a Result. The engine throws nothing itself, but the
/// standard library does if there is no memory left. Here that becomes an error. A
/// program for the browser is built without exceptions: there it stops at once.
template <class Function>
[[nodiscard]] std::invoke_result_t<Function> guarded(Function&& function) {
    // So short that the message itself needs no memory.
    static constexpr const char* message = "memory is full";
    try {
        return std::forward<Function>(function)();
    } catch (const std::bad_alloc&) {
        return fail(ErrorCode::memory, message);
    } catch (const std::length_error&) {
        return fail(ErrorCode::memory, message);
    }
}

} // namespace quarry
