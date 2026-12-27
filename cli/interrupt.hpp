#pragma once

#include "engine/common/cancel.hpp"

/// Ctrl+C stops the statement that runs, and nothing else.
namespace quarry::cli {

/// The token that Ctrl+C cancels.
[[nodiscard]] const CancelToken& interrupt_token();

/// From here on Ctrl+C is handled. Without a statement that runs it ends the program as always, and so
/// does a second one, if the first did not help.
void handle_interrupts();

/// While it lives, there is a statement that can be stopped.
class Interruptible {
  public:
    Interruptible();
    ~Interruptible();
    /// Something else begins. A Ctrl+C from before does not stop it, but another one does.
    void go_on() const;
    Interruptible(const Interruptible&) = delete;
    Interruptible(Interruptible&&) = delete;
    Interruptible& operator=(const Interruptible&) = delete;
    Interruptible& operator=(Interruptible&&) = delete;
};

} // namespace quarry::cli
