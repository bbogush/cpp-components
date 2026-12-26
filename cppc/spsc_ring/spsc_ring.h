/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_SPSC_RING_H
#define CPPC_SPSC_RING_H

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace cppc::spsc_ring {

// Bounded FIFO queue between one producer thread and one consumer thread. Push and pop are
// wait-free and never allocate. Elements are copied in and out, so T must be trivially copyable.
//
// try_push() and get_free_space() are called from the producer thread only. try_pop() and
// is_empty() are called from the consumer thread only. A side may move to another thread if the
// handover synchronizes, for example through a thread start or join.
//
// head and tail are counters that only increase, so with 64 bits they never wrap in practice. Each
// side keeps a copy of the other side's counter and reloads it only when the ring looks full or
// empty. In steady state a batch of pushes or pops then moves the other side's cache line once,
// not once per element. Each counter shares its cache line with the copy written by the same
// thread, so no line is written by both threads.
//
// The elements are stored inline, so a large ring should be allocated on the heap.
template<typename T, size_t capacity>
    requires std::is_trivially_copyable_v<T> && (std::has_single_bit(capacity))
class SpscRing {
public:
    SpscRing() = default;
    ~SpscRing() = default;

    SpscRing(const SpscRing &) = delete;
    SpscRing &operator=(const SpscRing &) = delete;
    SpscRing(SpscRing &&) = delete;
    SpscRing &operator=(SpscRing &&) = delete;

    static constexpr size_t get_capacity() noexcept
    {
        return capacity;
    }

    // False when the ring is full. value is then not queued.
    [[nodiscard]] bool try_push(const T &value) noexcept
    {
        const uint64_t current_tail = tail.load(std::memory_order_relaxed);
        if (current_tail - cached_head == capacity) {
            // Acquire, so that the consumer has finished reading the slot before it is reused.
            cached_head = head.load(std::memory_order_acquire);
            if (current_tail - cached_head == capacity) {
                return false;
            }
        }

        buffer[current_tail & mask] = value;
        // Release, so that the element is visible before its index.
        tail.store(current_tail + 1, std::memory_order_release);
        return true;
    }

    // The number of elements that can be pushed now. The consumer can only add room meanwhile, so
    // that many pushes that follow all succeed, which lets a producer queue a group of elements
    // all or nothing. Reads the consumer's counter, so call it once per group rather than once
    // per push.
    size_t get_free_space() noexcept
    {
        const uint64_t current_tail = tail.load(std::memory_order_relaxed);
        // Acquire, as in try_push(), so that the consumer has finished reading the slots before
        // they are reused.
        cached_head = head.load(std::memory_order_acquire);
        return static_cast<size_t>(capacity - (current_tail - cached_head));
    }

    // False when the ring is empty. value is then unchanged.
    [[nodiscard]] bool try_pop(T &value) noexcept
    {
        const uint64_t current_head = head.load(std::memory_order_relaxed);
        if (current_head == cached_tail) {
            cached_tail = tail.load(std::memory_order_acquire);
            if (current_head == cached_tail) {
                return false;
            }
        }

        value = buffer[current_head & mask];
        // Release, so that the slot is read before the producer may reuse it.
        head.store(current_head + 1, std::memory_order_release);
        return true;
    }

    bool is_empty() const noexcept
    {
        return head.load(std::memory_order_relaxed) == tail.load(std::memory_order_acquire);
    }

private:
    static constexpr uint64_t mask = capacity - 1;

    // Producer line. tail is read by the consumer.
    alignas(64) std::atomic<uint64_t> tail { 0 };
    uint64_t cached_head = 0;
    // Consumer line. head is read by the producer.
    alignas(64) std::atomic<uint64_t> head { 0 };
    uint64_t cached_tail = 0;
    alignas(64) std::array<T, capacity> buffer {};
};

} // namespace cppc::spsc_ring

#endif // CPPC_SPSC_RING_H
