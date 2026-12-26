/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/spsc_ring/spsc_ring.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace {

using cppc::spsc_ring::SpscRing;

// Several fields derived from one sequence number, so a torn element does not match its check.
struct Record {
    uint64_t sequence = 0;
    uint64_t square = 0;
    uint64_t inverted = 0;
    uint32_t low = 0;
    uint32_t high = 0;

    static Record make(uint64_t sequence)
    {
        return { sequence, sequence * sequence, ~sequence, static_cast<uint32_t>(sequence),
            static_cast<uint32_t>(sequence >> 32U) };
    }

    bool operator==(const Record &) const = default;
};

template<typename T, size_t capacity>
concept Queueable = requires { typename SpscRing<T, capacity>; };

} // namespace

TEST(SpscRingTest, RejectsUnsupportedTypesAndCapacities)
{
    static_assert(Queueable<uint32_t, 1>);
    static_assert(Queueable<Record, 1024>);
    static_assert(!Queueable<uint32_t, 0>);
    static_assert(!Queueable<uint32_t, 3>);
    static_assert(!Queueable<std::string, 8>);
}

TEST(SpscRingTest, StartsEmpty)
{
    SpscRing<uint32_t, 4> ring;
    uint32_t value = 7;

    EXPECT_EQ(ring.get_capacity(), 4U);
    EXPECT_EQ(ring.get_free_space(), 4U);
    EXPECT_TRUE(ring.is_empty());
    EXPECT_FALSE(ring.try_pop(value));
    EXPECT_EQ(value, 7U);
}

TEST(SpscRingTest, PopsInPushOrder)
{
    SpscRing<uint32_t, 4> ring;

    ASSERT_TRUE(ring.try_push(1));
    ASSERT_TRUE(ring.try_push(2));
    ASSERT_TRUE(ring.try_push(3));
    EXPECT_FALSE(ring.is_empty());

    uint32_t value = 0;
    for (const uint32_t expected : { 1U, 2U, 3U }) {
        ASSERT_TRUE(ring.try_pop(value));
        EXPECT_EQ(value, expected);
    }
    EXPECT_TRUE(ring.is_empty());
    EXPECT_FALSE(ring.try_pop(value));
}

TEST(SpscRingTest, RejectsPushWhenFull)
{
    SpscRing<uint32_t, 4> ring;
    for (uint32_t i = 0; i < 4; ++i) {
        ASSERT_TRUE(ring.try_push(i));
    }

    EXPECT_FALSE(ring.try_push(4));

    // A pop frees one slot.
    uint32_t value = 0;
    ASSERT_TRUE(ring.try_pop(value));
    EXPECT_EQ(value, 0U);
    EXPECT_TRUE(ring.try_push(4));
    EXPECT_FALSE(ring.try_push(5));
    for (const uint32_t expected : { 1U, 2U, 3U, 4U }) {
        ASSERT_TRUE(ring.try_pop(value));
        EXPECT_EQ(value, expected);
    }
}

TEST(SpscRingTest, FreeSpaceFollowsPushesAndPops)
{
    SpscRing<uint32_t, 4> ring;

    ASSERT_TRUE(ring.try_push(1));
    ASSERT_TRUE(ring.try_push(2));
    EXPECT_EQ(ring.get_free_space(), 2U);
    ASSERT_TRUE(ring.try_push(3));
    ASSERT_TRUE(ring.try_push(4));
    EXPECT_EQ(ring.get_free_space(), 0U);

    // Pops by the consumer are seen without a failed push first.
    uint32_t value = 0;
    ASSERT_TRUE(ring.try_pop(value));
    ASSERT_TRUE(ring.try_pop(value));
    EXPECT_EQ(ring.get_free_space(), 2U);
    EXPECT_TRUE(ring.try_push(5));
    EXPECT_TRUE(ring.try_push(6));
    EXPECT_FALSE(ring.try_push(7));
}

TEST(SpscRingTest, WrapsAroundManyTimes)
{
    SpscRing<Record, 4> ring;
    uint64_t pushed = 0;
    uint64_t popped = 0;
    Record record;

    // Three pushes and three pops per round, so the slots used shift on every round.
    for (int round = 0; round < 100; ++round) {
        for (int i = 0; i < 3; ++i) {
            ASSERT_TRUE(ring.try_push(Record::make(pushed++)));
        }
        for (int i = 0; i < 3; ++i) {
            ASSERT_TRUE(ring.try_pop(record));
            ASSERT_EQ(record, Record::make(popped++));
        }
    }
    EXPECT_TRUE(ring.is_empty());
}

TEST(SpscRingTest, WorksWithCapacityOne)
{
    SpscRing<uint32_t, 1> ring;
    uint32_t value = 0;

    for (uint32_t i = 0; i < 10; ++i) {
        ASSERT_TRUE(ring.try_push(i));
        ASSERT_FALSE(ring.try_push(i));
        ASSERT_TRUE(ring.try_pop(value));
        ASSERT_EQ(value, i);
        ASSERT_FALSE(ring.try_pop(value));
    }
}

TEST(SpscRingTest, TransfersEveryElementBetweenThreads)
{
    // Small, so that the ring is often full and often empty.
    using Ring = SpscRing<Record, 8>;
    constexpr uint64_t count = 200'000;
    const auto ring = std::make_unique<Ring>();

    std::thread producer([&ring]() {
        for (uint64_t sequence = 0; sequence < count; ++sequence) {
            const auto record = Record::make(sequence);
            while (!ring->try_push(record)) {
                std::this_thread::yield();
            }
        }
    });

    uint64_t expected = 0;
    uint64_t mismatches = 0;
    Record record;
    while (expected < count) {
        if (!ring->try_pop(record)) {
            std::this_thread::yield();
            continue;
        }
        if (record != Record::make(expected)) {
            ++mismatches;
        }
        ++expected;
    }
    producer.join();

    EXPECT_EQ(mismatches, 0U);
    EXPECT_TRUE(ring->is_empty());
}

TEST(SpscRingTest, PushesWithinFreeSpaceSucceedWhileTheConsumerPops)
{
    using Ring = SpscRing<Record, 8>;
    constexpr uint64_t count = 200'000;
    // Groups of 3 do not divide the capacity, so a group often finds only part of the room it
    // needs.
    constexpr uint64_t group = 3;
    const auto ring = std::make_unique<Ring>();

    uint64_t failed_pushes = 0;
    std::thread producer([&ring, &failed_pushes]() {
        for (uint64_t sequence = 0; sequence < count; sequence += group) {
            while (ring->get_free_space() < group) {
                std::this_thread::yield();
            }
            for (uint64_t i = sequence; i < sequence + group; ++i) {
                if (!ring->try_push(Record::make(i))) {
                    ++failed_pushes;
                }
            }
        }
    });

    constexpr uint64_t pushed = (count + group - 1) / group * group;
    uint64_t expected = 0;
    uint64_t mismatches = 0;
    Record record;
    while (expected < pushed) {
        if (!ring->try_pop(record)) {
            std::this_thread::yield();
            continue;
        }
        if (record != Record::make(expected)) {
            ++mismatches;
        }
        ++expected;
    }
    producer.join();

    EXPECT_EQ(failed_pushes, 0U);
    EXPECT_EQ(mismatches, 0U);
}
