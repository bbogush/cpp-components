/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "executor.h"

#include "cppc/logger/logger.h"

#include <cerrno>
#include <cstdlib>
#include <exception>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace cppc::executor {

Executor::Executor() : Executor(DoorbellHandler {})
{
}

Executor::Executor(DoorbellHandler doorbell_handler, std::chrono::nanoseconds spin_time) :
    // CONCURRENCY_HINT_1 - avoid redundant locking if only one thread runs the io_context
    io_context(BOOST_ASIO_CONCURRENCY_HINT_1), doorbell(io_context),
    work(boost::asio::make_work_guard(io_context)), doorbell_handler(std::move(doorbell_handler)),
    spin_time(spin_time)
{
}

std::error_code Executor::start()
{
    if (is_stopping.load(std::memory_order_acquire) ||
        is_start_called.exchange(true, std::memory_order_acq_rel)) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    // Before the thread starts, so nothing races with the doorbell setup.
    if (doorbell_handler) {
        if (const auto ec = setup_doorbell()) {
            return ec;
        }
    }

    // std::thread reports a failure to create the thread only by throwing; keep it here.
    try {
        thread = std::thread([this]() { run(); });
    } catch (const std::system_error &e) {
        return e.code();
    }

    thread_handle = thread.native_handle();
    thread_id = thread.get_id();
    is_started.store(true, std::memory_order_release);
    return {};
}

namespace {

void flush_log_and_abort()
{
    logger::flush_log();
    std::abort();
}

} // namespace

void Executor::run() noexcept
{
    // Components do not throw, but a callback might. An exception escaping a handler would
    // leave its operation half done, so log it and terminate on purpose instead of letting
    // it reach std::terminate without a message.
    try {
        io_context.run();
    } catch (const std::exception &e) {
        CPPC_LOG_CRITICAL("Executor: unhandled exception in a callback: {}", e.what());
        flush_log_and_abort();
    } catch (...) {
        CPPC_LOG_CRITICAL("Executor: unhandled unknown exception in a callback");
        flush_log_and_abort();
    }
}

Executor::~Executor()
{
    stop(true);
}

void Executor::stop(bool is_force_stop)
{
    const bool was_stopping = is_stopping.exchange(true, std::memory_order_acq_rel);

    if (!is_started.load(std::memory_order_acquire)) {
        return;
    }

    if (!was_stopping) {
        if (doorbell_fd >= 0) {
            // The pending doorbell wait is outstanding work; cancel it so run() can return.
            boost::asio::post(io_context, [this]() {
                doorbell_state.store(DoorbellState::idle, std::memory_order_relaxed);
                boost::system::error_code ec;
                doorbell.cancel(ec);
            });
        }
        work.reset();
    }
    if (is_force_stop) {
        io_context.stop();
    }

    if (std::this_thread::get_id() == thread_id) {
        return;
    }
    if (thread.joinable()) {
        thread.join();
    }
}

std::error_code Executor::set_priority(int priority)
{
    if (priority < 0 || priority > get_max_priority()) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    if (!is_started.load(std::memory_order_acquire) ||
        is_stopping.load(std::memory_order_acquire)) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    sched_param sch_params {};
    sch_params.sched_priority = priority;

    const int policy = (priority == 0) ? SCHED_OTHER : SCHED_RR;
    const int ret = pthread_setschedparam(thread_handle, policy, &sch_params);
    if (ret != 0) {
        return { ret, std::generic_category() };
    }

    return {};
}

std::error_code Executor::get_priority(int &priority)
{
    if (!is_started.load(std::memory_order_acquire) ||
        is_stopping.load(std::memory_order_acquire)) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    int policy = 0;
    sched_param sch_params {};
    const int ret = pthread_getschedparam(thread_handle, &policy, &sch_params);
    if (ret != 0) {
        return { ret, std::generic_category() };
    }

    priority = sch_params.sched_priority;
    return {};
}

std::error_code Executor::set_cpu_affinity(size_t cpu_id)
{
    if (cpu_id >= CPU_SETSIZE) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    if (!is_started.load(std::memory_order_acquire) ||
        is_stopping.load(std::memory_order_acquire)) {
        return std::make_error_code(std::errc::invalid_argument);
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);

    const int ret = pthread_setaffinity_np(thread_handle, sizeof(cpu_set_t), &cpuset);
    if (ret != 0) {
        return { ret, std::generic_category() };
    }

    return {};
}

int Executor::get_max_priority()
{
    return sched_get_priority_max(SCHED_RR);
}

void Executor::ring() noexcept
{
    // Both sides use read-modify-write on doorbell_state, so they are totally ordered. If this
    // exchange comes after the executor arms, it reads armed and wakes the executor. If it comes
    // before, the executor's next exchange reads rung and acquires the item pushed before this
    // call, and the executor runs the handler.
    if (doorbell_state.exchange(DoorbellState::rung, std::memory_order_acq_rel) ==
        DoorbellState::armed) {
        write_doorbell();
    }
}

std::error_code Executor::setup_doorbell()
{
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (fd < 0) {
        return { errno, std::generic_category() };
    }

    boost::system::error_code ec;
    doorbell.assign(fd, ec);
    if (ec) {
        ::close(fd);
        return static_cast<std::error_code>(ec);
    }

    // The descriptor owns the eventfd from here and closes it on destruction.
    doorbell_fd = fd;
    // Armed from the start: a ring() before the first wait writes the eventfd, and the wait
    // completes as soon as the thread runs it.
    doorbell_state.store(DoorbellState::armed, std::memory_order_release);
    start_doorbell_wait();
    return {};
}

void Executor::start_doorbell_wait()
{
    doorbell.async_read_some(boost::asio::buffer(&doorbell_counter, sizeof(doorbell_counter)),
        boost::asio::bind_allocator(boost::asio::recycling_allocator<void> {},
            [this](const boost::system::error_code &ec, size_t) { handle_doorbell(ec); }));
}

void Executor::handle_doorbell(const boost::system::error_code &ec)
{
    if (ec) {
        if (ec != boost::asio::error::operation_aborted) {
            CPPC_LOG_ERROR("Executor doorbell: {}", ec.message());
        }
        doorbell_state.store(DoorbellState::idle, std::memory_order_relaxed);
        return;
    }

    // Once stopping, pending items are not handled and no new wait is started (the cancel
    // posted by stop() may have run already).
    if (is_stopping.load(std::memory_order_acquire)) {
        doorbell_state.store(DoorbellState::idle, std::memory_order_relaxed);
        return;
    }

    // A ring that came while the executor was arming wakes it while it still polls. The
    // polling then handles that ring.
    if (!is_polling) {
        is_polling = true;
        poll_doorbell();
    }
    // The handler itself may have called stop().
    if (!is_stopping.load(std::memory_order_acquire)) {
        start_doorbell_wait();
    }
}

void Executor::poll_doorbell()
{
    if (is_stopping.load(std::memory_order_acquire)) {
        is_polling = false;
        return;
    }

    // Idle before the handler drains, so an item pushed after its last check leaves rung. An
    // exchange, not a store: see ring(). A load first, so that polling without rings leaves the
    // cache line shared with the ringing threads instead of taking it on every step.
    const bool is_rung = doorbell_state.load(std::memory_order_relaxed) == DoorbellState::rung &&
        doorbell_state.exchange(DoorbellState::idle, std::memory_order_acq_rel) ==
            DoorbellState::rung;
    if (!is_rung && !doorbell_work_remains) {
        if (spin_time.count() > 0 && std::chrono::steady_clock::now() < spin_deadline) {
            post_poll_doorbell();
            return;
        }
        if (doorbell_state.exchange(DoorbellState::armed, std::memory_order_acq_rel) !=
            DoorbellState::rung) {
            // Sleeps until a ring writes the eventfd that start_doorbell_wait() waits on.
            is_polling = false;
            return;
        }
        // A ring came after the idle exchange above, and this exchange took it. Back to idle
        // before the drain, so that rings during the drain and the spin after it make no
        // syscall. An exchange, not a store: a ring between the two exchanges may have pushed
        // an item, and it must be visible to the drain.
        doorbell_state.exchange(DoorbellState::idle, std::memory_order_acq_rel);
    }

    doorbell_work_remains = doorbell_handler();
    if (spin_time.count() > 0) {
        // Saturates, so a spin_time near its maximum means always spin instead of overflowing.
        const auto now = std::chrono::steady_clock::now();
        spin_deadline = spin_time < std::chrono::steady_clock::time_point::max() - now ?
            now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(spin_time) :
            std::chrono::steady_clock::time_point::max();
    }
    // Comes back after other ready handlers instead of starving them.
    post_poll_doorbell();
}

void Executor::post_poll_doorbell()
{
    post([this]() { poll_doorbell(); });
}

void Executor::write_doorbell() noexcept
{
    wakeup_count.fetch_add(1, std::memory_order_relaxed);
    const uint64_t one = 1;
    // eventfd write fails only if the counter would overflow, which ring() cannot reach,
    // so a failure is ignored. The result must still be used: write() is warn_unused_result.
    if (::write(doorbell_fd, &one, sizeof(one)) < 0) {
        return;
    }
}

} // namespace cppc::executor
