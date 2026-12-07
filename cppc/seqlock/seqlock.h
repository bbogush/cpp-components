/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_SEQLOCK_H
#define CPPC_SEQLOCK_H

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace cppc::seqlock {

// Shares a small value between one writer thread and any number of reader threads. The writer
// never waits. A reader retries while a write overlaps its copy, so it always returns a value
// that was written as a whole, and always the latest one.
//
// The value is stored as 64-bit atomic words. Readers race with the writer by design, and a race
// on non-atomic memory is undefined behavior even if the torn copy is discarded. Relaxed atomic
// accesses make the race well-defined, and fences order them (H.-J. Boehm, "Can Seqlocks Get
// Along with Programming Language Memory Models?").
//
// write() copies T into the words with std::memcpy and read() converts them back with
// std::bit_cast, so the size of T must be a multiple of 8 bytes. T must also have no padding
// bytes. Their values are indeterminate, and so would be the value of a word copied from them.
// Pad T with explicit members if needed. Before the first write, read() returns a T with all
// bytes zero.
//
// The lock is aligned to a 64-byte cache line. A value of up to 56 bytes then shares one line with
// the counter, so a read loads one line. No other data shares the lock's lines, so writes to
// neighboring data do not force readers to reload them.
//
// write() is called from one thread only. read() is called from any thread.
template<typename T>
    requires std::is_trivially_copyable_v<T> && (sizeof(T) % sizeof(uint64_t) == 0)
class alignas(64) SeqLock {
public:
    void write(const T &value) noexcept
    {
        const auto *src = reinterpret_cast<const std::byte *>(&value);

        const uint64_t start = seq.load(std::memory_order_relaxed);
        // Odd: a write is in progress. The fence keeps the new words from becoming visible
        // before the odd counter.
        seq.store(start + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);

        for (size_t i = 0; i < word_count; ++i) {
            uint64_t word;
            std::memcpy(&word, src + i * sizeof(uint64_t), sizeof word);
            words[i].store(word, std::memory_order_relaxed);
        }

        seq.store(start + 2, std::memory_order_release);
    }

    T read() const noexcept
    {
        Words buffer;
        for (;;) {
            const uint64_t before = seq.load(std::memory_order_acquire);
            if ((before & 1U) != 0) {
                // A write takes a few nanoseconds, much less than yielding to the kernel.
                pause();
                continue;
            }

            for (size_t i = 0; i < word_count; ++i) {
                buffer[i] = words[i].load(std::memory_order_relaxed);
            }

            // The fence keeps the word loads from moving after the second counter load.
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq.load(std::memory_order_relaxed) == before) {
                return std::bit_cast<T>(buffer);
            }
        }
    }

private:
    static constexpr size_t word_count = sizeof(T) / sizeof(uint64_t);
    using Words = std::array<uint64_t, word_count>;

    static void pause() noexcept
    {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ __volatile__("yield");
#endif
    }

    std::atomic<uint64_t> seq { 0 };
    std::array<std::atomic<uint64_t>, word_count> words {};
};

} // namespace cppc::seqlock

#endif // CPPC_SEQLOCK_H
