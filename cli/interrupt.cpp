#include "interrupt.hpp"

#include <atomic>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <csignal>
#endif

namespace quarry::cli {

namespace {

std::atomic<bool> is_running = false;
static_assert(std::atomic<bool>::is_always_lock_free);
/// Set before the handler, which must not call anything that takes a lock.
const CancelToken* token = nullptr;

/// Whether there was something to stop.
bool interrupt() noexcept {
    if (!is_running.load() || token->is_cancelled())
        return false;
    token->cancel();
    return true;
}

#ifdef _WIN32
/// Windows calls it in a thread of its own.
BOOL WINAPI on_event(DWORD event) { return event == CTRL_C_EVENT && interrupt() ? TRUE : FALSE; }
#else
extern "C" void on_signal(int signal) {
    if (interrupt())
        return;
    // Both functions are allowed here. The signal comes again when this function is at its end.
    static_cast<void>(std::signal(signal, SIG_DFL));
    static_cast<void>(std::raise(signal));
}
#endif

} // namespace

const CancelToken& interrupt_token() {
    static const CancelToken the_token;
    return the_token;
}

void handle_interrupts() {
    token = &interrupt_token();
#ifdef _WIN32
    static_cast<void>(SetConsoleCtrlHandler(on_event, TRUE));
#else
    struct sigaction action = {};
    action.sa_handler = on_signal;
    action.sa_flags = SA_RESTART; // reading and writing go on
    static_cast<void>(sigaction(SIGINT, &action, nullptr));
#endif
}

Interruptible::Interruptible() {
    interrupt_token().reset();
    is_running.store(true);
}
void Interruptible::go_on() const { interrupt_token().reset(); }
Interruptible::~Interruptible() { is_running.store(false); }

} // namespace quarry::cli
