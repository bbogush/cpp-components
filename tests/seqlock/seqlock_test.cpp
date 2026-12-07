/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/seqlock/seqlock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

using cppc::seqlock::SeqLock;

// 56 bytes of mixed fields with no padding: the largest value that shares a cache line with the
// counter.
struct Record {
    double real0 = 0;
    double real1 = 0;
    double real2 = 0;
    double real3 = 0;
    int64_t int0 = 0;
    int64_t int1 = 0;
    uint32_t uint0 = 0;
    uint32_t uint1 = 0;

    bool operator==(const Record &) const = default;
};

template<typename T>
concept Storable = requires { typename SeqLock<T>; };

static_assert(Storable<uint64_t>);
static_assert(Storable<Record>);
static_assert(!Storable<uint32_t>);
static_assert(!Storable<std::array<char, 12>>);
static_assert(!Storable<std::vector<int>>);

// The counter and a 56-byte value share one cache line.
static_assert(sizeof(SeqLock<Record>) == 64);
static_assert(alignof(SeqLock<Record>) == 64);

TEST(SeqLockTest, read_before_write_returns_zero_value)
{
    const SeqLock<Record> lock;

    EXPECT_EQ(lock.read(), Record {});
}

TEST(SeqLockTest, read_returns_written_word)
{
    SeqLock<uint64_t> lock;

    lock.write(42);

    EXPECT_EQ(lock.read(), 42U);
}

TEST(SeqLockTest, read_returns_latest_written_struct)
{
    SeqLock<Record> lock;
    const Record first { 1.5, 2.25, 1.75, 3.0, 100, 101, 1, 1 };
    const Record second { -0.5, 0.125, 1e9, 1e-9, -1, 202, 0xffffffff, 2 };

    lock.write(first);
    EXPECT_EQ(lock.read(), first);

    lock.write(second);
    EXPECT_EQ(lock.read(), second);
}

// Every word of a written value holds the same number, so a value assembled from two writes
// has words that differ.
struct Words {
    std::array<uint64_t, 7> values {};
};

TEST(SeqLockTest, concurrent_readers_never_see_torn_or_older_values)
{
    constexpr int reader_count = 3;
    constexpr auto duration = std::chrono::milliseconds { 200 };
    constexpr uint64_t min_reads = 1000;

    SeqLock<Words> lock;
    std::atomic<bool> is_writing { true };
    // The writer keeps writing until every reader has done min_reads reads. Under Valgrind the
    // writer can use up the whole duration before a reader starts.
    std::atomic<int> ready_readers { 0 };

    struct ReaderResult {
        uint64_t reads = 0;
        uint64_t torn = 0;
        uint64_t older = 0;
    };
    std::vector<ReaderResult> results(reader_count);
    std::vector<std::thread> readers;
    readers.reserve(reader_count);
    for (int r = 0; r < reader_count; ++r) {
        readers.emplace_back(
            [&lock, &is_writing, &ready_readers, &result = results[static_cast<size_t>(r)]]() {
                uint64_t previous = 0;
                while (is_writing.load(std::memory_order_acquire)) {
                    const auto value = lock.read().values;
                    if (++result.reads == min_reads) {
                        ready_readers.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (std::ranges::any_of(value,
                            [&value](uint64_t word) { return word != value[0]; })) {
                        ++result.torn;
                    }
                    if (value[0] < previous) {
                        ++result.older;
                    }
                    previous = value[0];
                }
            });
    }

    const auto end = std::chrono::steady_clock::now() + duration;
    uint64_t counter = 0;
    while (std::chrono::steady_clock::now() < end ||
        ready_readers.load(std::memory_order_relaxed) < reader_count) {
        ++counter;
        Words value;
        value.values.fill(counter);
        lock.write(value);
    }
    is_writing.store(false, std::memory_order_release);

    for (auto &reader : readers) {
        reader.join();
    }

    for (int r = 0; r < reader_count; ++r) {
        const auto &result = results[static_cast<size_t>(r)];
        EXPECT_GE(result.reads, min_reads) << "reader " << r;
        EXPECT_EQ(result.torn, 0U) << "reader " << r;
        EXPECT_EQ(result.older, 0U) << "reader " << r;
    }
    Words expected;
    expected.values.fill(counter);
    EXPECT_EQ(lock.read().values, expected.values);
}

} // namespace
