/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_EXECUTOR_H
#define CPPC_EXECUTOR_H

#include <boost/asio.hpp>

#include <pthread.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <system_error>
#include <thread>

namespace cppc::executor {

class Executor {
public:
    // Drains the caller's queues on the executor thread. Returns true if work remains; the
    // handler is then called again after other ready handlers run.
    using DoorbellHandler = std::function<bool()>;

    // Neither constructor starts the executor nor can fail; call start().
    // Executor without a doorbell; ring() is a no-op.
    Executor();
    // Executor that runs doorbell_handler on its thread after ring(). With a nonzero spin_time
    // it keeps polling for rings until spin_time has passed since the handler last ran, and only
    // then sleeps on the doorbell. A producer that rings within that time makes no syscall. The
    // executor thread stays busy while it polls, and other callbacks still run in between.
    explicit Executor(DoorbellHandler doorbell_handler,
        std::chrono::nanoseconds spin_time = std::chrono::nanoseconds { 0 });
    ~Executor();
    Executor(const Executor &) = delete;
    Executor(Executor &&) = delete;
    Executor &operator=(const Executor &) = delete;
    Executor &operator=(Executor &&) = delete;

    // Sets up the doorbell (when there is a doorbell handler) and starts the thread.
    // Can be called once: returns invalid_argument if already called or after stop(), and a
    // failed start cannot be retried. Callbacks posted before start() run once it has started.
    // Must not be called concurrently with stop().
    std::error_code start();
    void stop(bool is_force_stop = false);
    std::error_code set_priority(int priority);
    std::error_code get_priority(int &priority);
    std::error_code set_cpu_affinity(size_t cpu_id);
    static int get_max_priority();

    // Wakes the executor to run the doorbell handler; call after pushing to a queue the
    // handler drains. Thread-safe, wait-free, no allocation. Writes to an eventfd only when
    // the executor is waiting on the doorbell, so a busy or polling executor costs no syscall.
    // No-op without a doorbell handler or before start().
    void ring() noexcept;

    // Number of times ring() woke the executor from its sleep on the doorbell. Each wake-up costs
    // the ringing thread a syscall.
    uint64_t get_wakeup_count() const noexcept
    {
        return wakeup_count.load(std::memory_order_relaxed);
    }

    inline boost::asio::io_context &get_context()
    {
        return io_context;
    }

    inline const boost::asio::io_context &get_context() const
    {
        return io_context;
    }

    template<typename F>
    void post(F &&callback)
    {
        boost::asio::post(io_context,
            boost::asio::bind_allocator(boost::asio::recycling_allocator<void> {},
                std::forward<F>(callback)));
    }

    template<typename F>
    void dispatch(F &&callback)
    {
        boost::asio::dispatch(io_context,
            boost::asio::bind_allocator(boost::asio::recycling_allocator<void> {},
                std::forward<F>(callback)));
    }

private:
    // The executor sets idle while it is awake and armed before it sleeps on the doorbell.
    // ring() sets rung.
    enum class DoorbellState : uint8_t {
        idle,
        rung,
        armed,
    };

    void run() noexcept;
    std::error_code setup_doorbell();
    void start_doorbell_wait();
    void handle_doorbell(const boost::system::error_code &ec);
    void poll_doorbell();
    void post_poll_doorbell();
    void write_doorbell() noexcept;

    boost::asio::io_context io_context;
    // Declared after io_context so it is destroyed (and its eventfd closed) first.
    boost::asio::posix::stream_descriptor doorbell;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work;
    std::thread thread;

    pthread_t thread_handle {};
    std::thread::id thread_id {};
    DoorbellHandler doorbell_handler;
    std::chrono::nanoseconds spin_time;
    int doorbell_fd = -1;

    std::atomic<bool> is_start_called { false };
    std::atomic<bool> is_started { false };
    std::atomic<bool> is_stopping { false };
    std::atomic<DoorbellState> doorbell_state { DoorbellState::idle };
    std::atomic<uint64_t> wakeup_count { 0 };
    // Executor thread only.
    uint64_t doorbell_counter = 0;
    bool is_polling = false;
    bool doorbell_work_remains = false;
    std::chrono::steady_clock::time_point spin_deadline;
};

} // namespace cppc::executor

#endif // CPPC_EXECUTOR_H
