/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/executor/executor.h"

#include <benchmark/benchmark.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>

namespace {

constexpr int callback_count = 4'000'000;
constexpr auto wait_timeout = std::chrono::seconds { 5 };

class PostFixture : public benchmark::Fixture {
public:
    using benchmark::Fixture::SetUp;
    using benchmark::Fixture::TearDown;

    void SetUp(const ::benchmark::State & /*state*/) override
    {
        executor = std::make_unique<cppc::executor::Executor>();
        if (const auto ec = executor->start()) {
            // SetUp cannot skip the benchmark; nothing can run without the executor.
            std::cerr << "Executor start failed: " << ec.message() << '\n';
            std::abort();
        }
    }

    void TearDown(const ::benchmark::State & /*state*/) override
    {
        if (executor) {
            executor->stop();
            executor.reset();
        }
    }

protected:
    std::unique_ptr<cppc::executor::Executor> executor;
};

} // namespace

BENCHMARK_DEFINE_F(PostFixture, post_throughput)(benchmark::State &state)
{
    // The loop variable only drives the iterations, which is Google Benchmark's idiom.
    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
    for (auto _ : state) {
        std::atomic<int> completions { 0 };

        for (int i = 0; i < callback_count; ++i) {
            executor->post(
                [&completions]() { completions.fetch_add(1, std::memory_order_relaxed); });
        }

        const auto deadline = std::chrono::steady_clock::now() + wait_timeout;
        while (completions.load(std::memory_order_relaxed) < callback_count &&
            std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }

        if (completions.load(std::memory_order_relaxed) != callback_count) {
            state.SkipWithError("post completions timed out");
            break;
        }

        state.SetItemsProcessed(callback_count);
    }
}

BENCHMARK_REGISTER_F(PostFixture, post_throughput)->UseRealTime();
