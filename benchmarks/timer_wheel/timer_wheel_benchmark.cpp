/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

// Cost of the timer wheel's operations with the default shape: 1,024 slots of one tick, then 128
// slots of 1,024 ticks. Ticks stand for milliseconds.

#include "cppc/timer_wheel/timer_wheel.h"

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <vector>

namespace {

using cppc::timer_wheel::TimerHandle;
using cppc::timer_wheel::TimerWheel;

constexpr size_t capacity = 16'384;

// Fills wheel with count timers spread over the next 60,000 ticks, as order timeouts would be.
void fill(TimerWheel<uint64_t> &wheel, size_t count)
{
    std::mt19937_64 random(1);
    TimerHandle handle;
    for (size_t i = 0; i < count; ++i) {
        if (wheel.schedule(wheel.get_now() + 1 + random() % 60'000, i, handle)) {
            std::abort();
        }
    }
}

// Schedules a timer 5,000 ticks ahead, in level 1, and cancels it, with range(0) others pending.
void schedule_and_cancel(benchmark::State &state)
{
    TimerWheel<uint64_t> wheel(capacity, 0);
    fill(wheel, static_cast<size_t>(state.range(0)));
    TimerHandle handle;

    // The loop variable only drives the iterations, which is Google Benchmark's idiom.
    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        if (wheel.schedule(5'000, 1, handle)) {
            state.SkipWithError("schedule failed");
            return;
        }
        wheel.cancel(handle);
    }
    state.SetItemsProcessed(state.iterations());
}

// Advances by one tick with no timer due, with range(0) timers pending in level 1.
void advance_without_timer_due(benchmark::State &state)
{
    constexpr uint64_t ahead = 120'000;
    TimerWheel<uint64_t> wheel(capacity, 0);
    std::vector<TimerHandle> handles(static_cast<size_t>(state.range(0)));
    // Moves the pending timers ahead again, before the wheel reaches them.
    const auto reschedule = [&wheel, &handles]() {
        for (auto &handle : handles) {
            wheel.cancel(handle);
            if (wheel.schedule(wheel.get_now() + ahead, 1, handle)) {
                std::abort();
            }
        }
    };
    reschedule();
    uint64_t fired = 0;

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        fired += wheel.advance(wheel.get_now() + 1, [](uint64_t) noexcept {});
        if (wheel.get_now() % 100'000 == 0) {
            state.PauseTiming();
            reschedule();
            state.ResumeTiming();
        }
    }
    if (fired != 0) {
        state.SkipWithError("a timer fired");
    }
    state.SetItemsProcessed(state.iterations());
}

// Schedules a timer for the next tick and advances to fire it.
void schedule_and_fire(benchmark::State &state)
{
    TimerWheel<uint64_t> wheel(capacity, 0);
    TimerHandle handle;
    uint64_t sum = 0;

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        const uint64_t now = wheel.get_now();
        if (wheel.schedule(now + 1, now, handle)) {
            state.SkipWithError("schedule failed");
            return;
        }
        wheel.advance(now + 1, [&sum](uint64_t value) noexcept { sum += value; });
    }
    benchmark::DoNotOptimize(sum);
    state.SetItemsProcessed(state.iterations());
}

// Advances over a whole lap of level 1 with range(0) timers spread over it, so that every timer is
// cascaded to level 0 and fired. Items are timers.
void cascade_and_fire(benchmark::State &state)
{
    const auto count = static_cast<size_t>(state.range(0));
    uint64_t sum = 0;

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        state.PauseTiming();
        TimerWheel<uint64_t> wheel(capacity, 0);
        fill(wheel, count);
        state.ResumeTiming();
        wheel.advance(60'000, [&sum](uint64_t value) noexcept { sum += value; });
    }
    benchmark::DoNotOptimize(sum);
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

} // namespace

BENCHMARK(schedule_and_cancel)->ArgName("pending")->Arg(0)->Arg(1'000)->Arg(16'000);
BENCHMARK(advance_without_timer_due)->ArgName("pending")->Arg(0)->Arg(1'000);
BENCHMARK(schedule_and_fire);
BENCHMARK(cascade_and_fire)->ArgName("timers")->Arg(1'000)->Arg(16'000);
