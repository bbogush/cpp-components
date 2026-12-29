/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_TIMER_WHEEL_H
#define CPPC_TIMER_WHEEL_H

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace cppc::timer_wheel {

// Refers to one scheduled timer. A default handle refers to none.
struct TimerHandle {
    uint32_t index = 0;
    // 0 is never issued, so a default handle matches no timer.
    uint32_t generation = 0;

    bool operator==(const TimerHandle &) const = default;
};

// Hierarchical hashed timing wheel with two levels (Varghese and Lauck). Level 0 has
// 2^level0_bits slots of one tick each. Level 1 has 2^level1_bits slots of 2^level0_bits ticks
// each. A timer in level 1 moves to level 0 when the wheel reaches the start of its slot, so every
// timer fires at its exact tick. A timer can expire at most horizon - 1 ticks ahead.
//
// The wheel reads no clock. Ticks are the caller's unit, such as milliseconds, and the caller
// moves the wheel forward with advance(). Schedule and cancel are O(1). Advance costs O(1) per
// timer fired or moved to level 0, plus a scan of a bitmap of the slots in use, so it skips empty
// ticks rather than visiting them one by one.
//
// The constructor allocates every node. No other call allocates. A handle stays safe to use after
// its timer fired or was cancelled, because each node counts its reuses.
//
// Not thread-safe: use from one thread only.
template<typename T, unsigned level0_bits = 10, unsigned level1_bits = 7>
    requires std::is_default_constructible_v<T> && std::is_copy_assignable_v<T> &&
    std::is_nothrow_move_constructible_v<T> && (level0_bits >= 1) && (level1_bits >= 1) &&
    (level0_bits + level1_bits < 63)
class TimerWheel {
public:
    // One more than the most ticks ahead a timer can expire.
    static constexpr uint64_t horizon = uint64_t { 1 } << (level0_bits + level1_bits);

    // capacity is the most timers pending at once. now is the current tick, which advance() has
    // already reached.
    TimerWheel(size_t capacity, uint64_t now) : nodes(capacity), current(now)
    {
        assert(capacity < no_node);
        for (size_t i = 0; i < capacity; ++i) {
            nodes[i].next = i + 1 < capacity ? static_cast<uint32_t>(i + 1) : no_node;
        }
        free_head = capacity == 0 ? no_node : 0;
    }

    ~TimerWheel() = default;

    // Handles refer to the nodes of one wheel.
    TimerWheel(const TimerWheel &) = delete;
    TimerWheel &operator=(const TimerWheel &) = delete;
    TimerWheel(TimerWheel &&) = delete;
    TimerWheel &operator=(TimerWheel &&) = delete;

    // Fires value at tick expiry. An expiry at or before the current tick fires at the next tick.
    // Returns std::errc::no_buffer_space when capacity timers are pending, and
    // std::errc::invalid_argument when expiry is horizon or more ticks ahead. out is unchanged on
    // error.
    std::error_code schedule(uint64_t expiry, const T &value, TimerHandle &out) noexcept(
        std::is_nothrow_copy_assignable_v<T>)
    {
        if (expiry > current && expiry - current >= horizon) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        if (free_head == no_node) {
            return std::make_error_code(std::errc::no_buffer_space);
        }
        const uint32_t index = free_head;
        auto &node = nodes[index];
        // Before the node leaves the free list, so that a copy that throws changes nothing.
        node.value = value;
        free_head = node.next;
        node.expiry = expiry;
        link(index, slot_for(expiry, current + 1));
        ++pending_count;
        out = { index, node.generation };
        return {};
    }

    // Does nothing for a handle whose timer is not pending.
    void cancel(TimerHandle handle) noexcept
    {
        if (!is_pending(handle)) {
            return;
        }
        // Moved out, so that what the value owns is freed now, not when the node is reused.
        [[maybe_unused]] const T discarded = std::move(nodes[handle.index].value);
        unlink(handle.index);
        release(handle.index);
    }

    bool is_pending(TimerHandle handle) const noexcept
    {
        return handle.index < nodes.size() && nodes[handle.index].generation == handle.generation &&
            nodes[handle.index].slot != no_slot;
    }

    // Moves the current tick to now and calls on_expired(T &value) for each timer whose expiry is
    // not after now, in the order of their expiry ticks. The order within one tick is unspecified.
    // The timer is released before its callback, so the callback may schedule and cancel. During a
    // callback get_now() is the tick being fired. A timer the callback schedules at or before that
    // tick fires at the next tick, in this call if that tick is not after now. now must not be
    // before the current tick. Returns the number of timers fired. The callback must be noexcept,
    // because the timers of a tick that has started firing would not fire after an exception. It
    // must not call advance(), which would replace the list of the timers being fired.
    template<typename OnExpired>
        requires std::is_nothrow_invocable_v<OnExpired &, T &>
    size_t advance(uint64_t now, OnExpired &&on_expired) noexcept
    {
        assert(now >= current);
#ifndef NDEBUG
        // advance() is noexcept with one return, so the flag is always cleared.
        assert(!is_advancing);
        is_advancing = true;
#endif
        size_t fired = 0;
        while (current < now) {
            if (pending_count == 0) {
                current = now;
                break;
            }
            // Only the ticks up to now are searched, so that a short advance stays cheap.
            const uint64_t next = std::min({ now, next_level0_tick(now), next_level1_start(now) });
            current = next;
            if ((current & level0_mask) == 0) {
                cascade(static_cast<size_t>((current >> level0_bits) & level1_mask));
            }
            fired += fire(static_cast<size_t>(current & level0_mask), on_expired);
        }
#ifndef NDEBUG
        is_advancing = false;
#endif
        return fired;
    }

    // The tick to call advance() at next, or std::nullopt when no timer is pending. It is never
    // after the earliest expiry. It is the earliest expiry when that timer is in level 0. Otherwise
    // it is the start of the level 1 slot of the earliest timer, where advance() moves the timer to
    // level 0. From then on it is exact. Called from a callback while timers of the current tick
    // are still to fire, it is the current tick.
    std::optional<uint64_t> get_next_expiry() const noexcept
    {
        if (pending_count == 0) {
            return std::nullopt;
        }
        // The firing list is in no bitmap.
        if (slots[firing_slot].head != no_node) {
            return current;
        }
        // Both levels, because a timer scheduled into level 1 may expire before one scheduled into
        // level 0 after the wheel moved on.
        return std::min(next_level0_tick(no_tick), next_level1_start(no_tick));
    }

    uint64_t get_now() const noexcept
    {
        return current;
    }

    size_t get_size() const noexcept
    {
        return pending_count;
    }

    size_t get_capacity() const noexcept
    {
        return nodes.size();
    }

    bool is_empty() const noexcept
    {
        return pending_count == 0;
    }

private:
    static constexpr size_t level0_size = size_t { 1 } << level0_bits;
    static constexpr size_t level1_size = size_t { 1 } << level1_bits;
    static constexpr uint64_t level0_mask = level0_size - 1;
    static constexpr uint64_t level1_mask = level1_size - 1;
    // The slots of level 0, then those of level 1, then the list of the timers being fired.
    static constexpr size_t firing_slot = level0_size + level1_size;
    static constexpr uint32_t no_node = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t no_slot = std::numeric_limits<uint32_t>::max();
    // A plain value rather than std::optional, whose two parts the hot loop would store separately
    // and load as one, which stalls store forwarding.
    static constexpr uint64_t no_tick = std::numeric_limits<uint64_t>::max();

    struct Node {
        T value {};
        uint64_t expiry = 0;
        // Links in the list of the node's slot, or in the free list through next.
        uint32_t prev = no_node;
        uint32_t next = no_node;
        uint32_t generation = 1;
        // no_slot while the node is free.
        uint32_t slot = no_slot;
    };

    struct Slot {
        uint32_t head = no_node;
        uint32_t tail = no_node;
    };

    // Marks the slots of one level that hold timers, so that finding the next one scans words
    // rather than slots.
    template<size_t bit_count>
    class SlotBitmap {
    public:
        void set(size_t bit) noexcept
        {
            words[bit / 64] |= uint64_t { 1 } << (bit % 64);
        }

        void reset(size_t bit) noexcept
        {
            words[bit / 64] &= ~(uint64_t { 1 } << (bit % 64));
        }

        bool test(size_t bit) const noexcept
        {
            return (words[bit / 64] >> (bit % 64) & 1) != 0;
        }

        // The distance from start to the first set bit at or after it, wrapping around to bit 0,
        // when it is less than limit. limit must not exceed bit_count. bit_count otherwise.
        size_t find_distance(size_t start, size_t limit) const noexcept
        {
            size_t distance = 0;
            while (distance < limit) {
                const size_t bit = (start + distance) % bit_count;
                const size_t offset = bit % 64;
                // Bits past bit_count are never set, so the shifted word holds only bits from bit
                // to the end of its word or of the bitmap.
                const uint64_t word = words[bit / 64] >> offset;
                if (word != 0) {
                    const size_t found = distance + static_cast<size_t>(std::countr_zero(word));
                    return found < limit ? found : bit_count;
                }
                distance += std::min(64 - offset, bit_count - bit);
            }
            return bit_count;
        }

    private:
        static constexpr size_t word_count = (bit_count + 63) / 64;

        std::array<uint64_t, word_count> words {};
    };

    // The slot of a timer, given the first tick that is not fired yet. A timer that is due goes to
    // that tick. Otherwise level 0 holds the timers of the next level0_size ticks, one tick per
    // slot. Level 1 holds the later ones by the level 0 lap they expire in.
    static size_t slot_for(uint64_t expiry, uint64_t first_unfired) noexcept
    {
        if (expiry <= first_unfired) {
            return static_cast<size_t>(first_unfired & level0_mask);
        }
        if (expiry - first_unfired < level0_size) {
            return static_cast<size_t>(expiry & level0_mask);
        }
        return level0_size + static_cast<size_t>((expiry >> level0_bits) & level1_mask);
    }

    // The first tick after the current one whose level 0 slot holds timers, if it is not after
    // last. no_tick otherwise.
    uint64_t next_level0_tick(uint64_t last) const noexcept
    {
        const auto start = static_cast<size_t>((current + 1) & level0_mask);
        const auto limit = static_cast<size_t>(std::min<uint64_t>(last - current, level0_size));
        const size_t distance = level0_slots.find_distance(start, limit);
        return distance == level0_size ? no_tick : current + 1 + distance;
    }

    // The start of the first lap after the current one whose level 1 slot holds timers, if it is
    // not after last. no_tick otherwise.
    uint64_t next_level1_start(uint64_t last) const noexcept
    {
        const uint64_t lap = current >> level0_bits;
        const auto start = static_cast<size_t>((lap + 1) & level1_mask);
        const auto limit = static_cast<size_t>(
            std::min<uint64_t>((last >> level0_bits) - lap, level1_size));
        const size_t distance = level1_slots.find_distance(start, limit);
        return distance == level1_size ? no_tick : (lap + 1 + distance) << level0_bits;
    }

    void link(uint32_t index, size_t slot) noexcept
    {
        auto &node = nodes[index];
        auto &list = slots[slot];
        node.slot = static_cast<uint32_t>(slot);
        node.prev = list.tail;
        node.next = no_node;
        if (list.tail == no_node) {
            list.head = index;
        } else {
            nodes[list.tail].next = index;
        }
        list.tail = index;
        mark(slot);
    }

    void unlink(uint32_t index) noexcept
    {
        auto &node = nodes[index];
        auto &list = slots[node.slot];
        if (node.prev == no_node) {
            list.head = node.next;
        } else {
            nodes[node.prev].next = node.next;
        }
        if (node.next == no_node) {
            list.tail = node.prev;
        } else {
            nodes[node.next].prev = node.prev;
        }
        if (list.head == no_node) {
            unmark(node.slot);
        }
    }

    void release(uint32_t index) noexcept
    {
        auto &node = nodes[index];
        node.slot = no_slot;
        // Skips 0, so that a default handle never matches.
        node.generation = node.generation == std::numeric_limits<uint32_t>::max() ?
            1 :
            node.generation + 1;
        node.next = free_head;
        free_head = index;
        --pending_count;
    }

    void mark(size_t slot) noexcept
    {
        if (slot < level0_size) {
            level0_slots.set(slot);
        } else if (slot < firing_slot) {
            level1_slots.set(slot - level0_size);
        }
    }

    void unmark(size_t slot) noexcept
    {
        if (slot < level0_size) {
            level0_slots.reset(slot);
        } else if (slot < firing_slot) {
            level1_slots.reset(slot - level0_size);
        }
    }

    // Takes the list of slot and leaves the slot empty.
    Slot detach(size_t slot) noexcept
    {
        const Slot list = std::exchange(slots[slot], Slot {});
        unmark(slot);
        return list;
    }

    // Moves the timers of the level 1 slot of the lap that starts at the current tick to level 0.
    // A timer a whole wheel turn later goes back to the same level 1 slot.
    void cascade(size_t level1_slot) noexcept
    {
        if (!level1_slots.test(level1_slot)) {
            return;
        }
        const Slot list = detach(level0_size + level1_slot);
        for (uint32_t index = list.head; index != no_node;) {
            const uint32_t next = nodes[index].next;
            // The current tick is fired after the cascade, so a timer due at it fires now.
            link(index, slot_for(nodes[index].expiry, current));
            index = next;
        }
    }

    // Fires the timers of a level 0 slot, which are all due at the current tick. They wait in the
    // firing list, so that a callback can cancel one that has not fired yet.
    template<typename OnExpired>
    size_t fire(size_t level0_slot, OnExpired &on_expired) noexcept
    {
        if (!level0_slots.test(level0_slot)) {
            return 0;
        }
        slots[firing_slot] = detach(level0_slot);
        for (uint32_t index = slots[firing_slot].head; index != no_node;
            index = nodes[index].next) {
            nodes[index].slot = static_cast<uint32_t>(firing_slot);
        }
        size_t fired = 0;
        while (slots[firing_slot].head != no_node) {
            const uint32_t index = slots[firing_slot].head;
            // Moved out, because a timer the callback schedules may reuse the node.
            T value = std::move(nodes[index].value);
            unlink(index);
            release(index);
            on_expired(value);
            ++fired;
        }
        return fired;
    }

    std::vector<Node> nodes;
    std::array<Slot, firing_slot + 1> slots {};
    SlotBitmap<level0_size> level0_slots;
    SlotBitmap<level1_size> level1_slots;
    uint32_t free_head = no_node;
    size_t pending_count = 0;
    uint64_t current = 0;
#ifndef NDEBUG
    // Catches a callback that calls advance(), which would replace the firing list.
    bool is_advancing = false;
#endif
};

} // namespace cppc::timer_wheel

#endif // CPPC_TIMER_WHEEL_H
