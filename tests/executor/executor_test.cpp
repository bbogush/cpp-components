/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/executor/executor.h"

#include <boost/asio/steady_timer.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace {

constexpr auto wait_timeout = std::chrono::seconds { 1 };

template<typename T>
bool wait_ready(const std::shared_future<T> &future)
{
    return future.wait_for(wait_timeout) == std::future_status::ready;
}

// Waits until predicate() holds or wait_timeout passes. Returns predicate().
template<typename Predicate>
bool wait_until(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + wait_timeout;
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    return predicate();
}

// Pushes item_count items one at a time and waits for the handler to take each before pushing the
// next. No later ring covers for a lost one, so every ring must wake the handler. Every other push
// follows the handler at once, to race with the executor arming right after it. The delay before
// the others sweeps to past a short spin_time, to race with the executor polling, arming at the
// end of its spin, and sleeping.
void expect_no_lost_wakeups(std::chrono::nanoseconds spin_time)
{
    constexpr uint64_t item_count = 20'000;
    std::atomic<uint64_t> produced { 0 };
    std::atomic<uint64_t> consumed { 0 };

    cppc::executor::Executor executor { [&produced, &consumed]() {
                                           consumed.store(produced.load(std::memory_order_acquire),
                                               std::memory_order_release);
                                           return false;
                                       },
        spin_time };
    ASSERT_FALSE(executor.start());

    for (uint64_t item = 1; item <= item_count; ++item) {
        // A busy wait, because a sleep this short would oversleep by the timer slack.
        const auto push_time = std::chrono::steady_clock::now() +
            std::chrono::microseconds { item % 2 * (item % 40) };
        while (std::chrono::steady_clock::now() < push_time) {}
        produced.store(item, std::memory_order_release);
        executor.ring();
        ASSERT_TRUE(wait_until([&consumed, item]() {
            return consumed.load(std::memory_order_acquire) == item;
        })) << "wake-up lost for item "
            << item;
    }

    executor.stop();
}

} // namespace

TEST(ExecutorTest, post_runs_callback)
{
    std::promise<void> done;
    const auto done_future = done.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post([&done]() { done.set_value(); });

    ASSERT_TRUE(wait_ready(done_future));
    executor.stop();
}

TEST(ExecutorTest, dispatch_runs_callback)
{
    std::promise<void> done;
    const auto done_future = done.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.dispatch([&done]() { done.set_value(); });

    ASSERT_TRUE(wait_ready(done_future));
    executor.stop();
}

TEST(ExecutorTest, post_runs_on_executor_thread)
{
    std::promise<std::thread::id> executor_thread_id;
    const auto executor_thread_id_future = executor_thread_id.get_future().share();
    const auto main_thread_id = std::this_thread::get_id();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post(
        [&executor_thread_id]() { executor_thread_id.set_value(std::this_thread::get_id()); });

    ASSERT_TRUE(wait_ready(executor_thread_id_future));
    EXPECT_NE(executor_thread_id_future.get(), main_thread_id);
    executor.stop();
}

TEST(ExecutorTest, get_context_accepts_posted_handlers)
{
    std::promise<void> done;
    const auto done_future = done.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    boost::asio::post(executor.get_context(), [&done]() { done.set_value(); });

    ASSERT_TRUE(wait_ready(done_future));
    executor.stop();
}

TEST(ExecutorTest, graceful_stop_drains_posted_handlers)
{
    constexpr int handler_count = 10;
    std::atomic<int> completed_handlers { 0 };

    std::promise<void> last_handler_done;
    const auto last_handler_done_future = last_handler_done.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    for (int i = 0; i < handler_count; ++i) {
        executor.post([&completed_handlers]() { completed_handlers.fetch_add(1); });
    }
    executor.post([&last_handler_done]() { last_handler_done.set_value(); });

    ASSERT_TRUE(wait_ready(last_handler_done_future));
    executor.stop();

    EXPECT_EQ(completed_handlers.load(), handler_count);
}

TEST(ExecutorTest, graceful_stop_from_executor_thread_does_not_deadlock)
{
    std::promise<void> stopped;
    const auto stopped_future = stopped.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post([&executor, &stopped]() {
        executor.stop();
        stopped.set_value();
    });

    ASSERT_TRUE(wait_ready(stopped_future));
}

TEST(ExecutorTest, force_stop_from_executor_thread_does_not_deadlock)
{
    std::promise<void> stopped;
    const auto stopped_future = stopped.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post([&executor, &stopped]() {
        executor.stop(true);
        stopped.set_value();
    });

    ASSERT_TRUE(wait_ready(stopped_future));
}

TEST(ExecutorTest, double_stop_is_idempotent)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.stop();
    executor.stop();
    executor.stop(true);
}

TEST(ExecutorTest, force_stop_from_another_thread)
{
    std::promise<void> handler_done;
    const auto handler_done_future = handler_done.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post([&handler_done]() { handler_done.set_value(); });

    ASSERT_TRUE(wait_ready(handler_done_future));

    std::promise<void> stop_done;
    const auto stop_done_future = stop_done.get_future().share();
    std::thread stopper([&executor, &stop_done]() {
        executor.stop(true);
        stop_done.set_value();
    });

    ASSERT_TRUE(wait_ready(stop_done_future));
    stopper.join();
}

TEST(ExecutorTest, set_priority_rejects_invalid_value)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    EXPECT_EQ(executor.set_priority(-1), std::make_error_code(std::errc::invalid_argument));
    EXPECT_EQ(executor.set_priority(executor.get_max_priority() + 1),
        std::make_error_code(std::errc::invalid_argument));
    executor.stop();
}

TEST(ExecutorTest, set_priority_rejects_stopped_executor)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.stop();

    EXPECT_EQ(executor.set_priority(1), std::make_error_code(std::errc::invalid_argument));
}

TEST(ExecutorTest, set_priority_zero_uses_other_policy)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());

    ASSERT_FALSE(executor.set_priority(0));

    int got = -1;
    ASSERT_FALSE(executor.get_priority(got));
    EXPECT_EQ(got, 0);

    executor.stop();
}

TEST(ExecutorTest, get_priority_returns_current_value)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());

    int priority = -1;
    EXPECT_FALSE(executor.get_priority(priority));
    EXPECT_GE(priority, 0);

    executor.stop();
}

TEST(ExecutorTest, get_priority_rejects_stopped_executor)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.stop();

    int priority = -1;
    EXPECT_EQ(executor.get_priority(priority), std::make_error_code(std::errc::invalid_argument));
}

TEST(ExecutorTest, set_cpu_affinity_rejects_invalid_value)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    EXPECT_EQ(executor.set_cpu_affinity(SIZE_MAX),
        std::make_error_code(std::errc::invalid_argument));
    executor.stop();
}

TEST(ExecutorTest, set_cpu_affinity_rejects_stopped_executor)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.stop();

    EXPECT_EQ(executor.set_cpu_affinity(0), std::make_error_code(std::errc::invalid_argument));
}

TEST(ExecutorTest, set_cpu_affinity_binds_to_cpu_zero)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());

    ASSERT_FALSE(executor.set_cpu_affinity(0));

    executor.stop();
}

TEST(ExecutorTest, thread_control_rejects_executor_stopped_from_its_thread)
{
    std::promise<void> checked;
    const auto checked_future = checked.get_future().share();

    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.post([&executor, &checked]() {
        executor.stop();
        int priority = -1;
        EXPECT_EQ(executor.set_priority(0), std::make_error_code(std::errc::invalid_argument));
        EXPECT_EQ(executor.get_priority(priority),
            std::make_error_code(std::errc::invalid_argument));
        EXPECT_EQ(executor.set_cpu_affinity(0), std::make_error_code(std::errc::invalid_argument));
        checked.set_value();
    });

    ASSERT_TRUE(wait_ready(checked_future));
}

TEST(ExecutorTest, ring_without_doorbell_handler_is_noop)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    executor.ring();
    executor.stop();
}

TEST(ExecutorTest, empty_doorbell_handler_means_no_doorbell)
{
    cppc::executor::Executor executor { cppc::executor::Executor::DoorbellHandler {} };
    ASSERT_FALSE(executor.start());
    executor.ring();
    executor.stop();
}

TEST(ExecutorTest, doorbell_handler_runs_on_executor_thread_after_ring)
{
    std::atomic<bool> pushed { false };
    std::promise<std::thread::id> handler_thread_id;
    const auto handler_thread_id_future = handler_thread_id.get_future().share();

    cppc::executor::Executor executor { [&pushed, &handler_thread_id]() {
        if (pushed.exchange(false)) {
            handler_thread_id.set_value(std::this_thread::get_id());
        }
        return false;
    } };
    ASSERT_FALSE(executor.start());

    pushed.store(true);
    executor.ring();

    ASSERT_TRUE(wait_ready(handler_thread_id_future));
    EXPECT_NE(handler_thread_id_future.get(), std::this_thread::get_id());
    executor.stop();
}

TEST(ExecutorTest, doorbell_handler_is_not_called_without_ring)
{
    std::atomic<int> calls { 0 };

    cppc::executor::Executor executor { [&calls]() {
        calls.fetch_add(1);
        return false;
    } };
    ASSERT_FALSE(executor.start());

    // Flush the executor queue: a spurious doorbell call would have run before this.
    std::promise<void> flushed;
    const auto flushed_future = flushed.get_future().share();
    executor.post([&flushed]() { flushed.set_value(); });
    ASSERT_TRUE(wait_ready(flushed_future));

    EXPECT_EQ(calls.load(), 0);
    executor.stop();
}

TEST(ExecutorTest, doorbell_handler_runs_again_while_work_remains)
{
    constexpr int batch_count = 5;
    std::atomic<int> remaining { 0 };
    std::promise<void> drained;
    const auto drained_future = drained.get_future().share();

    cppc::executor::Executor executor { [&remaining, &drained]() {
        if (remaining.load() == 0) {
            return false;
        }
        // Drain one batch per call, as a handler with a budget would.
        if (remaining.fetch_sub(1) == 1) {
            drained.set_value();
            return false;
        }
        return true;
    } };
    ASSERT_FALSE(executor.start());

    remaining.store(batch_count);
    executor.ring();

    ASSERT_TRUE(wait_ready(drained_future));
    EXPECT_EQ(remaining.load(), 0);
    executor.stop();
}

TEST(ExecutorTest, doorbell_does_not_lose_wakeups)
{
    expect_no_lost_wakeups(std::chrono::nanoseconds { 0 });
}

TEST(ExecutorTest, spinning_doorbell_does_not_lose_wakeups)
{
    // Short enough that the executor also goes to sleep while the producer yields.
    expect_no_lost_wakeups(std::chrono::microseconds { 20 });
}

TEST(ExecutorTest, graceful_stop_with_doorbell_handler_does_not_hang)
{
    std::promise<void> stopped;
    const auto stopped_future = stopped.get_future().share();

    cppc::executor::Executor executor { []() { return false; } };
    ASSERT_FALSE(executor.start());

    std::thread stopper([&executor, &stopped]() {
        executor.stop();
        stopped.set_value();
    });

    ASSERT_TRUE(wait_ready(stopped_future));
    stopper.join();
}

TEST(ExecutorTest, graceful_stop_from_doorbell_handler_does_not_deadlock)
{
    std::atomic<bool> pushed { false };
    // The handler needs the executor, which exists only after the handler is passed in.
    cppc::executor::Executor *self = nullptr;
    std::promise<void> stopped;
    const auto stopped_future = stopped.get_future().share();

    cppc::executor::Executor executor { [&self, &pushed, &stopped]() {
        if (pushed.exchange(false)) {
            self->stop();
            stopped.set_value();
        }
        return false;
    } };
    ASSERT_FALSE(executor.start());
    self = &executor;

    pushed.store(true);
    executor.ring();

    ASSERT_TRUE(wait_ready(stopped_future));
}

TEST(ExecutorTest, destroying_executor_with_doorbell_handler_does_not_hang)
{
    std::promise<void> destroyed;
    const auto destroyed_future = destroyed.get_future().share();

    std::thread owner([&destroyed]() {
        {
            cppc::executor::Executor executor { []() { return false; } };
            ASSERT_FALSE(executor.start());
            executor.ring();
        }
        destroyed.set_value();
    });

    ASSERT_TRUE(wait_ready(destroyed_future));
    owner.join();
}

TEST(ExecutorTest, doorbell_handler_is_not_called_after_stop)
{
    std::atomic<int> calls { 0 };
    std::promise<void> rung;
    const auto rung_future = rung.get_future().share();

    cppc::executor::Executor executor { [&calls]() {
        calls.fetch_add(1);
        return false;
    } };
    ASSERT_FALSE(executor.start());

    // stop() then ring() on the executor thread: the doorbell completes while stopping.
    executor.post([&executor, &rung]() {
        executor.stop();
        executor.ring();
        rung.set_value();
    });

    ASSERT_TRUE(wait_ready(rung_future));
    executor.stop(); // joins: every pending handler has run or been dropped
    EXPECT_EQ(calls.load(), 0);
}

TEST(ExecutorTest, doorbell_handler_with_remaining_work_is_not_called_after_stop)
{
    std::atomic<int> calls { 0 };
    cppc::executor::Executor *self = nullptr;

    cppc::executor::Executor executor { [&self, &calls]() {
        // Stops on the first call but reports remaining work, which would call it again.
        if (calls.fetch_add(1) == 0) {
            self->stop();
        }
        return true;
    } };
    ASSERT_FALSE(executor.start());
    self = &executor;

    executor.ring();

    const auto deadline = std::chrono::steady_clock::now() + wait_timeout;
    while (calls.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    ASSERT_EQ(calls.load(), 1);

    executor.stop();
    EXPECT_EQ(calls.load(), 1);
}

TEST(ExecutorTest, ring_wakes_idle_executor_without_spin)
{
    std::atomic<int> pushed { 0 };
    std::atomic<int> handled { 0 };

    cppc::executor::Executor executor { [&pushed, &handled]() {
        handled.store(pushed.load());
        return false;
    } };
    ASSERT_FALSE(executor.start());

    for (int i = 1; i <= 2; ++i) {
        pushed.store(i);
        executor.ring();
        ASSERT_TRUE(wait_until([&handled, i]() { return handled.load() == i; }));
        // Let the executor go to sleep on the doorbell.
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
    }

    EXPECT_EQ(executor.get_wakeup_count(), 2U);
    executor.stop();
}

TEST(ExecutorTest, spinning_executor_handles_rings_without_wakeups)
{
    constexpr int ring_count = 20;
    std::atomic<int> pushed { 0 };
    std::atomic<int> handled { 0 };

    cppc::executor::Executor executor { [&pushed, &handled]() {
                                           handled.store(pushed.load());
                                           return false;
                                       },
        std::chrono::seconds { 10 } };
    ASSERT_FALSE(executor.start());

    // The first ring wakes the executor, which then polls for the rest of the test.
    for (int i = 1; i <= ring_count; ++i) {
        pushed.store(i);
        executor.ring();
        ASSERT_TRUE(wait_until([&handled, i]() { return handled.load() == i; }));
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    }

    EXPECT_EQ(executor.get_wakeup_count(), 1U);
    executor.stop();
}

TEST(ExecutorTest, maximum_spin_time_spins_without_overflow)
{
    constexpr int ring_count = 5;
    std::atomic<int> pushed { 0 };
    std::atomic<int> handled { 0 };

    cppc::executor::Executor executor { [&pushed, &handled]() {
                                           handled.store(pushed.load());
                                           return false;
                                       },
        std::chrono::nanoseconds::max() };
    ASSERT_FALSE(executor.start());

    // An overflowing spin deadline would lie in the past, so every ring would wake a sleeping
    // executor.
    for (int i = 1; i <= ring_count; ++i) {
        pushed.store(i);
        executor.ring();
        ASSERT_TRUE(wait_until([&handled, i]() { return handled.load() == i; }));
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    }

    EXPECT_EQ(executor.get_wakeup_count(), 1U);
    executor.stop();
}

TEST(ExecutorTest, spinning_executor_sleeps_after_spin_time)
{
    std::atomic<int> pushed { 0 };
    std::atomic<int> handled { 0 };

    cppc::executor::Executor executor { [&pushed, &handled]() {
                                           handled.store(pushed.load());
                                           return false;
                                       },
        std::chrono::milliseconds { 1 } };
    ASSERT_FALSE(executor.start());

    for (int i = 1; i <= 2; ++i) {
        pushed.store(i);
        executor.ring();
        ASSERT_TRUE(wait_until([&handled, i]() { return handled.load() == i; }));
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
    }

    EXPECT_EQ(executor.get_wakeup_count(), 2U);
    executor.stop();
}

TEST(ExecutorTest, spinning_executor_runs_posted_callbacks_and_timers)
{
    std::atomic<bool> handled { false };
    cppc::executor::Executor executor { [&handled]() {
                                           handled.store(true);
                                           return false;
                                       },
        std::chrono::seconds { 10 } };
    ASSERT_FALSE(executor.start());

    executor.ring();
    ASSERT_TRUE(wait_until([&handled]() { return handled.load(); }));

    std::promise<void> posted;
    const auto posted_future = posted.get_future().share();
    executor.post([&posted]() { posted.set_value(); });
    ASSERT_TRUE(wait_ready(posted_future));

    std::promise<void> fired;
    const auto fired_future = fired.get_future().share();
    boost::asio::steady_timer timer(executor.get_context());
    executor.post([&timer, &fired]() {
        timer.expires_after(std::chrono::milliseconds { 1 });
        timer.async_wait([&fired](const boost::system::error_code &) { fired.set_value(); });
    });
    ASSERT_TRUE(wait_ready(fired_future));

    executor.stop();
}

TEST(ExecutorTest, spinning_doorbell_handler_runs_again_while_work_remains)
{
    constexpr int batch_count = 5;
    std::atomic<int> remaining { 0 };
    std::promise<void> drained;
    const auto drained_future = drained.get_future().share();

    cppc::executor::Executor executor { [&remaining, &drained]() {
                                           if (remaining.load() == 0) {
                                               return false;
                                           }
                                           if (remaining.fetch_sub(1) == 1) {
                                               drained.set_value();
                                               return false;
                                           }
                                           return true;
                                       },
        std::chrono::seconds { 10 } };
    ASSERT_FALSE(executor.start());

    remaining.store(batch_count);
    executor.ring();

    ASSERT_TRUE(wait_ready(drained_future));
    EXPECT_EQ(remaining.load(), 0);
    EXPECT_EQ(executor.get_wakeup_count(), 1U);
    executor.stop();
}

TEST(ExecutorTest, graceful_stop_of_spinning_executor_does_not_hang)
{
    std::atomic<bool> handled { false };
    std::promise<void> stopped;
    const auto stopped_future = stopped.get_future().share();

    cppc::executor::Executor executor { [&handled]() {
                                           handled.store(true);
                                           return false;
                                       },
        std::chrono::seconds { 10 } };
    ASSERT_FALSE(executor.start());
    executor.ring();
    ASSERT_TRUE(wait_until([&handled]() { return handled.load(); }));

    std::thread stopper([&executor, &stopped]() {
        executor.stop();
        stopped.set_value();
    });

    ASSERT_TRUE(wait_ready(stopped_future));
    stopper.join();
}

TEST(ExecutorTest, start_rejects_second_start)
{
    cppc::executor::Executor executor {};
    ASSERT_FALSE(executor.start());
    EXPECT_EQ(executor.start(), std::make_error_code(std::errc::invalid_argument));
    executor.stop();
}

TEST(ExecutorTest, start_rejects_stopped_executor)
{
    cppc::executor::Executor executor {};
    executor.stop();
    EXPECT_EQ(executor.start(), std::make_error_code(std::errc::invalid_argument));
}

TEST(ExecutorTest, executor_can_be_destroyed_without_start)
{
    cppc::executor::Executor executor { []() { return false; } };
    executor.ring();
}

TEST(ExecutorTest, callback_posted_before_start_runs_after_start)
{
    std::promise<void> done;
    const auto done_future = done.get_future().share();

    cppc::executor::Executor executor {};
    executor.post([&done]() { done.set_value(); });
    EXPECT_EQ(done_future.wait_for(std::chrono::milliseconds { 50 }), std::future_status::timeout);

    ASSERT_FALSE(executor.start());
    ASSERT_TRUE(wait_ready(done_future));
    executor.stop();
}

TEST(ExecutorTest, thread_control_rejects_executor_not_started)
{
    cppc::executor::Executor executor {};
    int priority = -1;
    EXPECT_EQ(executor.set_priority(0), std::make_error_code(std::errc::invalid_argument));
    EXPECT_EQ(executor.get_priority(priority), std::make_error_code(std::errc::invalid_argument));
    EXPECT_EQ(executor.set_cpu_affinity(0), std::make_error_code(std::errc::invalid_argument));
}

TEST(ExecutorTest, ring_before_start_is_noop)
{
    std::atomic<int> calls { 0 };

    cppc::executor::Executor executor { [&calls]() {
        calls.fetch_add(1);
        return false;
    } };
    executor.ring();
    ASSERT_FALSE(executor.start());

    // Flush the executor queue: a doorbell call triggered by the early ring() would run first.
    std::promise<void> flushed;
    const auto flushed_future = flushed.get_future().share();
    executor.post([&flushed]() { flushed.set_value(); });
    ASSERT_TRUE(wait_ready(flushed_future));

    EXPECT_EQ(calls.load(), 0);
    executor.stop();
}

TEST(ExecutorDeathTest, exception_escaping_callback_aborts)
{
    // The executor runs its own thread, so re-execute the test binary in the death test child.
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(
        {
            cppc::executor::Executor executor {};
            if (executor.start()) {
                return;
            }
            executor.post([]() { throw std::runtime_error("boom"); });
            executor.stop();
        },
        "");
}
