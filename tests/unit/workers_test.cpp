#include "engine/common/cancel.hpp"
#include "engine/common/workers.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <set>
#include <thread>
#include <vector>

using namespace quarry;

TEST_CASE("every call has its own number and the first one is made by the caller") {
    Workers workers(4);
    CHECK(workers.count() == (Workers::has_threads() ? 4 : 1));
    for (int round = 0; round < 200; ++round) {
        std::vector<std::atomic<int>> calls(4);
        std::atomic<bool> own_thread = false;
        const std::thread::id caller = std::this_thread::get_id();
        workers.run(4, [&](std::size_t number) {
            ++calls[number];
            if (number == 0)
                own_thread = std::this_thread::get_id() == caller;
        });
        REQUIRE(own_thread);
        REQUIRE(calls[0] == 1);
        for (const auto& count : calls)
            REQUIRE(count <= 1);
    }
}

TEST_CASE("all threads work if there is enough to do") {
    if (!Workers::has_threads())
        return;
    Workers workers(3);
    std::atomic<int> begun = 0;
    // Each call waits for the others, so it only ends if all of them run at once.
    workers.run(3, [&](std::size_t /*number*/) {
        ++begun;
        while (begun < 3)
            std::this_thread::yield();
    });
    CHECK(begun == 3);
}

TEST_CASE("one group of threads serves several callers and calls inside of calls") {
    if (!Workers::has_threads())
        return;
    Workers workers(3);
    std::atomic<int> sum = 0;
    const auto call = [&] {
        for (int round = 0; round < 50; ++round) {
            std::atomic<int> next = 0;
            workers.run(3, [&](std::size_t /*number*/) {
                while (next++ < 20)
                    workers.run(2, [&](std::size_t number) { sum += number == 0 ? 1 : 0; });
            });
        }
    };
    std::thread first(call);
    std::thread second(call);
    first.join();
    second.join();
    CHECK(sum == 2'000);
}

TEST_CASE("an error that comes late does not take the place of the one of an earlier task") {
    using namespace std::chrono_literals;
    Workers workers(2);
    std::atomic<int> late = 0;
    for (int round = 0; round < 20; ++round) {
        std::atomic<bool> second_runs = false;
        std::atomic<bool> first_fails = false;
        const auto done = run_tasks(&workers, 2, [&](std::size_t task) -> Result<void> {
            if (task == 1) {
                second_runs = true;
                while (!first_fails)
                    std::this_thread::yield();
                std::this_thread::sleep_for(3ms); // now the other error is known
                ++late;
                return fail(ErrorCode::damaged, "the second");
            }
            // Without a free thread the second one does not come.
            for (int wait = 0; wait < 200 && !second_runs; ++wait)
                std::this_thread::sleep_for(1ms);
            first_fails = true;
            return fail(ErrorCode::damaged, "the first");
        });
        REQUIRE_FALSE(done);
        REQUIRE(done.error().message == "the first");
    }
    CHECK((late > 0 || !Workers::has_threads()));
}

TEST_CASE("a token is cancelled by any copy, and after a number of questions") {
    const CancelToken token;
    const CancelToken copy = token; // NOLINT(performance-unnecessary-copy-initialization)
    CHECK_FALSE(token.should_stop());
    copy.cancel();
    CHECK(token.is_cancelled());
    CHECK(token.should_stop());
    CHECK(copy.late_questions() == 1);
    token.reset();
    CHECK_FALSE(copy.should_stop());
    token.cancel_after(2);
    CHECK_FALSE(token.should_stop());
    CHECK_FALSE(token.should_stop());
    CHECK(token.should_stop());
    CHECK(token.should_stop());
}

TEST_CASE("large values are destroyed later, but before their workers are") {
    static constexpr std::uint64_t large = 1'000'000;
    // Says when the last one of its copies is gone.
    const auto value = std::make_shared<int>(1);
    {
        Workers workers(1);
        workers.hold_discarded(true);
        workers.discard(std::shared_ptr(value), 10);
        CHECK(value.use_count() == 1); // so little is not worth it
        std::shared_ptr<int> gone = value;
        workers.discard(std::move(gone), large);
        CHECK(gone == nullptr); // NOLINT(bugprone-use-after-move)
        if (!Workers::has_threads()) {
            CHECK(value.use_count() == 1);
            CHECK(workers.discarded_bytes() == 0);
            CHECK(workers.wait_for_discarded({}));
            return;
        }
        workers.discard(std::shared_ptr(value), 2 * large);
        CHECK(value.use_count() == 3);
        CHECK(workers.discarded_bytes() == 3 * large);
        const CancelToken cancel;
        cancel.cancel();
        CHECK(workers.wait_for_discarded(cancel).error().code == ErrorCode::cancelled);
        workers.hold_discarded(false);
        CHECK(workers.wait_for_discarded({}));
        CHECK(value.use_count() == 1);
        CHECK(workers.discarded_bytes() == 0);
        workers.hold_discarded(true);
        workers.discard(std::shared_ptr(value), large);
        CHECK(value.use_count() == 2);
    }
    CHECK(value.use_count() == 1);
}
