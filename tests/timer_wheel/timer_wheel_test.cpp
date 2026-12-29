/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/timer_wheel/timer_wheel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using cppc::timer_wheel::TimerHandle;
using cppc::timer_wheel::TimerWheel;

// 4 slots of 1 tick in level 0, 4 slots of 4 ticks in level 1, so that cascades and the horizon
// are a few ticks away.
using SmallWheel = TimerWheel<int, 2, 2>;

static_assert(SmallWheel::horizon == 16);

// advance() takes only a callback that cannot throw.
template<typename Callback>
concept AdvanceAccepts = requires(SmallWheel &wheel, Callback callback) {
    wheel.advance(0, callback);
};

static_assert(AdvanceAccepts<void (*)(int) noexcept>);
static_assert(!AdvanceAccepts<void (*)(int)>);
static_assert(TimerWheel<int>::horizon == 131'072);

// A fired timer: its value and the tick the wheel was at.
struct Fired {
    int value = 0;
    uint64_t tick = 0;

    bool operator==(const Fired &) const = default;
};

// Advances wheel to now and returns the timers fired, with the tick of each.
template<typename Wheel>
std::vector<Fired> advance(Wheel &wheel, uint64_t now)
{
    std::vector<Fired> fired;
    const size_t count = wheel.advance(now,
        [&wheel, &fired](int value) noexcept { fired.push_back({ value, wheel.get_now() }); });
    EXPECT_EQ(count, fired.size());
    return fired;
}

template<typename Wheel>
TimerHandle schedule(Wheel &wheel, uint64_t expiry, int value)
{
    TimerHandle handle;
    EXPECT_FALSE(wheel.schedule(expiry, value, handle)) << expiry;
    return handle;
}

} // namespace

TEST(TimerWheelTest, new_wheel_is_empty)
{
    const SmallWheel wheel(8, 100);

    EXPECT_TRUE(wheel.is_empty());
    EXPECT_EQ(wheel.get_size(), 0U);
    EXPECT_EQ(wheel.get_capacity(), 8U);
    EXPECT_EQ(wheel.get_now(), 100U);
    EXPECT_EQ(wheel.get_next_expiry(), std::nullopt);
    EXPECT_FALSE(wheel.is_pending(TimerHandle {}));
}

TEST(TimerWheelTest, timer_fires_at_its_tick)
{
    TimerWheel<std::string> wheel(4, 0);
    TimerHandle handle;
    ASSERT_FALSE(wheel.schedule(5, "five", handle));
    EXPECT_TRUE(wheel.is_pending(handle));
    EXPECT_EQ(wheel.get_size(), 1U);

    std::vector<std::string> fired;
    const auto record = [&fired](std::string &value) noexcept { fired.push_back(value); };
    EXPECT_EQ(wheel.advance(4, record), 0U);
    EXPECT_TRUE(fired.empty());
    EXPECT_EQ(wheel.advance(5, record), 1U);

    EXPECT_EQ(fired, std::vector<std::string> { "five" });
    EXPECT_FALSE(wheel.is_pending(handle));
    EXPECT_TRUE(wheel.is_empty());
    EXPECT_EQ(wheel.get_now(), 5U);
}

TEST(TimerWheelTest, timers_fire_in_the_order_of_their_ticks)
{
    SmallWheel wheel(8, 0);
    schedule(wheel, 3, 3);
    schedule(wheel, 1, 1);
    schedule(wheel, 2, 2);

    EXPECT_EQ(advance(wheel, 3),
        (std::vector<Fired> {
            { 1, 1 },
            { 2, 2 },
            { 3, 3 }
    }));
}

TEST(TimerWheelTest, due_timer_fires_at_the_next_tick)
{
    SmallWheel wheel(8, 10);
    schedule(wheel, 10, 1);
    schedule(wheel, 3, 2);
    EXPECT_EQ(wheel.get_next_expiry(), 11U);

    const auto fired = advance(wheel, 11);

    ASSERT_EQ(fired.size(), 2U);
    EXPECT_EQ(fired[0].tick, 11U);
    EXPECT_EQ(fired[1].tick, 11U);
}

TEST(TimerWheelTest, timer_of_level_1_fires_at_its_exact_tick)
{
    // Level 0 holds ticks 1 to 4 from tick 0, so every expiry from 5 is in level 1.
    for (uint64_t expiry = 5; expiry < SmallWheel::horizon; ++expiry) {
        SmallWheel wheel(8, 0);
        schedule(wheel, expiry, 7);

        EXPECT_TRUE(advance(wheel, expiry - 1).empty()) << expiry;
        EXPECT_EQ(advance(wheel, expiry),
            (std::vector<Fired> {
                { 7, expiry }
        }))
            << expiry;
    }
}

TEST(TimerWheelTest, timer_fires_at_its_exact_tick_from_any_start)
{
    // Every start within a lap of level 1 and every expiry within the horizon.
    for (uint64_t start = 0; start < SmallWheel::horizon; ++start) {
        for (uint64_t ahead = 1; ahead < SmallWheel::horizon; ++ahead) {
            SmallWheel wheel(8, start);
            schedule(wheel, start + ahead, 1);

            const auto early = advance(wheel, start + ahead - 1);
            const auto on_time = advance(wheel, start + ahead);

            EXPECT_TRUE(early.empty()) << start << " " << ahead;
            EXPECT_EQ(on_time,
                (std::vector<Fired> {
                    { 1, start + ahead }
            }))
                << start << " " << ahead;
        }
    }
}

TEST(TimerWheelTest, one_advance_over_many_laps_fires_every_timer_in_order)
{
    SmallWheel wheel(16, 0);
    for (int i = 15; i >= 1; --i) {
        schedule(wheel, static_cast<uint64_t>(i), i);
    }

    const auto fired = advance(wheel, 1'000);

    ASSERT_EQ(fired.size(), 15U);
    for (size_t i = 0; i < fired.size(); ++i) {
        EXPECT_EQ(fired[i], (Fired { static_cast<int>(i + 1), i + 1 }));
    }
    EXPECT_EQ(wheel.get_now(), 1'000U);
}

TEST(TimerWheelTest, schedule_rejects_an_expiry_beyond_the_horizon)
{
    SmallWheel wheel(8, 100);
    TimerHandle handle { 5, 9 };

    EXPECT_EQ(wheel.schedule(100 + SmallWheel::horizon, 1, handle),
        std::make_error_code(std::errc::invalid_argument));

    EXPECT_EQ(handle, (TimerHandle { 5, 9 }));
    EXPECT_TRUE(wheel.is_empty());
    EXPECT_FALSE(wheel.schedule(100 + SmallWheel::horizon - 1, 1, handle));
}

TEST(TimerWheelTest, schedule_fails_when_every_node_is_pending)
{
    SmallWheel wheel(2, 0);
    schedule(wheel, 1, 1);
    const auto second = schedule(wheel, 2, 2);
    TimerHandle handle { 5, 9 };

    EXPECT_EQ(wheel.schedule(3, 3, handle), std::make_error_code(std::errc::no_buffer_space));
    EXPECT_EQ(handle, (TimerHandle { 5, 9 }));

    wheel.cancel(second);
    EXPECT_FALSE(wheel.schedule(3, 3, handle));
}

TEST(TimerWheelTest, wheel_without_capacity_rejects_every_timer)
{
    SmallWheel wheel(0, 0);
    TimerHandle handle;

    EXPECT_EQ(wheel.schedule(1, 1, handle), std::make_error_code(std::errc::no_buffer_space));
}

TEST(TimerWheelTest, cancelled_timer_does_not_fire)
{
    SmallWheel wheel(8, 0);
    const auto near = schedule(wheel, 2, 1);
    const auto far = schedule(wheel, 9, 2);
    schedule(wheel, 9, 3);

    wheel.cancel(near);
    wheel.cancel(far);

    EXPECT_FALSE(wheel.is_pending(near));
    EXPECT_FALSE(wheel.is_pending(far));
    EXPECT_EQ(wheel.get_size(), 1U);
    EXPECT_EQ(advance(wheel, 20),
        (std::vector<Fired> {
            { 3, 9 }
    }));
}

TEST(TimerWheelTest, cancel_of_a_timer_that_is_not_pending_does_nothing)
{
    SmallWheel wheel(1, 0);
    const auto first = schedule(wheel, 1, 1);
    wheel.cancel(first);
    wheel.cancel(first);
    wheel.cancel(TimerHandle {});
    wheel.cancel(TimerHandle { 7, 1 });

    // The only node is reused, with a new generation.
    const auto second = schedule(wheel, 2, 2);
    ASSERT_EQ(second.index, first.index);
    wheel.cancel(first);

    EXPECT_TRUE(wheel.is_pending(second));
    EXPECT_EQ(advance(wheel, 2),
        (std::vector<Fired> {
            { 2, 2 }
    }));
    wheel.cancel(second);
    EXPECT_TRUE(wheel.is_empty());
}

TEST(TimerWheelTest, callback_can_cancel_a_timer_of_the_same_tick)
{
    SmallWheel wheel(8, 0);
    TimerHandle first;
    TimerHandle second;
    ASSERT_FALSE(wheel.schedule(3, 1, first));
    ASSERT_FALSE(wheel.schedule(3, 2, second));

    std::vector<int> fired;
    wheel.advance(3, [&](int value) noexcept {
        fired.push_back(value);
        // Whichever fires first cancels the other.
        wheel.cancel(value == 1 ? second : first);
    });

    EXPECT_EQ(fired.size(), 1U);
    EXPECT_TRUE(wheel.is_empty());
}

TEST(TimerWheelTest, timer_the_callback_schedules_fires_in_the_same_advance_when_due)
{
    SmallWheel wheel(8, 0);
    schedule(wheel, 2, 1);

    std::vector<Fired> fired;
    wheel.advance(6, [&](int value) noexcept {
        fired.push_back({ value, wheel.get_now() });
        if (value == 1) {
            // Due at once, so at the next tick.
            schedule(wheel, wheel.get_now(), 2);
            schedule(wheel, 5, 3);
            // After the advance.
            schedule(wheel, 9, 4);
        }
    });

    EXPECT_EQ(fired,
        (std::vector<Fired> {
            { 1, 2 },
            { 2, 3 },
            { 3, 5 }
    }));
    EXPECT_EQ(advance(wheel, 9),
        (std::vector<Fired> {
            { 4, 9 }
    }));
}

TEST(TimerWheelTest, timer_the_callback_schedules_at_the_last_tick_fires_in_the_next_advance)
{
    SmallWheel wheel(8, 0);
    schedule(wheel, 2, 1);

    std::vector<int> fired;
    wheel.advance(2, [&](int value) noexcept {
        fired.push_back(value);
        if (value == 1) {
            schedule(wheel, 2, 2);
        }
    });

    EXPECT_EQ(fired, std::vector<int> { 1 });
    EXPECT_EQ(wheel.get_next_expiry(), 3U);
    EXPECT_EQ(advance(wheel, 3),
        (std::vector<Fired> {
            { 2, 3 }
    }));
}

TEST(TimerWheelTest, callback_can_reuse_the_node_of_the_timer_it_fires_for)
{
    SmallWheel wheel(1, 0);
    schedule(wheel, 1, 1);

    std::vector<int> fired;
    wheel.advance(3, [&](int value) noexcept {
        fired.push_back(value);
        if (value < 3) {
            schedule(wheel, wheel.get_now() + 1, value + 1);
        }
    });

    EXPECT_EQ(fired, (std::vector<int> { 1, 2, 3 }));
    EXPECT_TRUE(wheel.is_empty());
}

TEST(TimerWheelTest, advance_of_an_empty_wheel_moves_the_current_tick)
{
    TimerWheel<int> wheel(8, 0);

    EXPECT_EQ(wheel.advance(1'000'000'000, [](int) noexcept {}), 0U);

    EXPECT_EQ(wheel.get_now(), 1'000'000'000U);
}

TEST(TimerWheelTest, next_expiry_is_exact_in_level_0_and_a_lower_bound_in_level_1)
{
    SmallWheel wheel(8, 1);
    const auto far = schedule(wheel, 13, 1);
    // 13 is in the lap of level 0 that starts at 12.
    EXPECT_EQ(wheel.get_next_expiry(), 12U);

    const auto near = schedule(wheel, 3, 2);
    EXPECT_EQ(wheel.get_next_expiry(), 3U);

    wheel.cancel(near);
    EXPECT_EQ(wheel.get_next_expiry(), 12U);
    EXPECT_TRUE(advance(wheel, 12).empty());
    EXPECT_EQ(wheel.get_next_expiry(), 13U);

    wheel.cancel(far);
    EXPECT_EQ(wheel.get_next_expiry(), std::nullopt);
}

TEST(TimerWheelTest, next_expiry_finds_a_level_1_timer_due_before_a_later_level_0_timer)
{
    TimerWheel<int> wheel(8, 0);
    // In level 1, because it is more than a lap of level 0 ahead.
    schedule(wheel, 1'100, 1);
    advance(wheel, 500);
    // In level 0, because it is less than a lap ahead now, though it expires later.
    schedule(wheel, 1'400, 2);

    // The start of the lap of the timer at 1,100, not 1,400.
    EXPECT_EQ(wheel.get_next_expiry(), 1'024U);
    EXPECT_TRUE(advance(wheel, 1'024).empty());
    EXPECT_EQ(wheel.get_next_expiry(), 1'100U);
}

TEST(TimerWheelTest, next_expiry_in_a_callback_counts_the_timers_still_to_fire)
{
    SmallWheel wheel(8, 0);
    schedule(wheel, 3, 1);
    schedule(wheel, 3, 2);
    std::vector<std::optional<uint64_t>> next;

    wheel.advance(3, [&](int) noexcept { next.push_back(wheel.get_next_expiry()); });

    // The other timer of tick 3 is still to fire after the first callback, and none after the
    // second.
    EXPECT_EQ(next, (std::vector<std::optional<uint64_t>> { 3, std::nullopt }));
}

TEST(TimerWheelTest, cancel_frees_what_the_value_owns)
{
    TimerWheel<std::shared_ptr<int>> wheel(8, 0);
    const auto owned = std::make_shared<int>(1);
    TimerHandle handle;
    ASSERT_FALSE(wheel.schedule(5, owned, handle));
    ASSERT_EQ(owned.use_count(), 2);

    wheel.cancel(handle);

    EXPECT_EQ(owned.use_count(), 1);
}

TEST(TimerWheelTest, firing_frees_what_the_value_owns)
{
    TimerWheel<std::shared_ptr<int>> wheel(8, 0);
    const auto owned = std::make_shared<int>(1);
    TimerHandle handle;
    ASSERT_FALSE(wheel.schedule(5, owned, handle));

    wheel.advance(5, [](std::shared_ptr<int> &) noexcept {});

    EXPECT_EQ(owned.use_count(), 1);
}

TEST(TimerWheelTest, callback_that_calls_advance_asserts)
{
    EXPECT_DEBUG_DEATH(
        {
            SmallWheel wheel(8, 0);
            schedule(wheel, 1, 1);
            wheel.advance(1, [&wheel](int) noexcept { wheel.advance(2, [](int) noexcept {}); });
        },
        "is_advancing");
}

TEST(TimerWheelTest, timer_a_whole_turn_ahead_waits_for_its_lap)
{
    // From tick 3, an expiry 15 ticks ahead is in the level 1 slot of the current lap.
    SmallWheel wheel(8, 3);
    schedule(wheel, 18, 1);

    EXPECT_EQ(wheel.get_next_expiry(), 16U);
    EXPECT_TRUE(advance(wheel, 17).empty());
    EXPECT_EQ(advance(wheel, 18),
        (std::vector<Fired> {
            { 1, 18 }
    }));
}

TEST(TimerWheelTest, wheel_with_more_than_64_slots_per_level_finds_its_timers)
{
    // 128 slots per level, so the bitmaps span two words.
    TimerWheel<int, 7, 7> wheel(8, 100);
    schedule(wheel, 100 + 127, 1);
    schedule(wheel, 100 + 128 * 100, 2);

    EXPECT_EQ(wheel.get_next_expiry(), 227U);
    EXPECT_EQ(advance(wheel, 100'000),
        (std::vector<Fired> {
            { 1, 227             },
            { 2, 100 + 128 * 100 }
    }));
}

TEST(TimerWheelTest, random_operations_fire_like_a_sorted_reference)
{
    SmallWheel wheel(32, 0);
    // Expiry and value of each pending timer, by handle index, as the reference.
    std::map<uint32_t, std::pair<uint64_t, int>> pending;
    std::map<uint32_t, TimerHandle> handles;
    std::mt19937_64 random(12345);
    int next_value = 0;
    size_t fired_count = 0;
    size_t cancelled_count = 0;

    for (int step = 0; step < 20'000; ++step) {
        const uint64_t now = wheel.get_now();
        switch (random() % 4) {
        case 0:
        case 1: {
            // Some due already, some up to the horizon.
            const uint64_t ahead = random() % (SmallWheel::horizon + 2);
            const uint64_t expiry = now + ahead > 2 ? now + ahead - 2 : 0;
            TimerHandle handle;
            const auto err = wheel.schedule(expiry, next_value, handle);
            if (pending.size() == wheel.get_capacity()) {
                EXPECT_EQ(err, std::make_error_code(std::errc::no_buffer_space));
                break;
            }
            ASSERT_FALSE(err);
            // A due timer fires at the next tick.
            pending[handle.index] = { std::max(expiry, now + 1), next_value++ };
            handles[handle.index] = handle;
            break;
        }
        case 2:
            if (!pending.empty()) {
                auto it = pending.begin();
                std::advance(it, static_cast<long>(random() % pending.size()));
                wheel.cancel(handles[it->first]);
                pending.erase(it);
                ++cancelled_count;
            }
            break;
        default: {
            const uint64_t target = now + random() % 40;
            std::multimap<uint64_t, int> expected;
            for (auto it = pending.begin(); it != pending.end();) {
                if (it->second.first <= target) {
                    expected.emplace(it->second.first, it->second.second);
                    it = pending.erase(it);
                } else {
                    ++it;
                }
            }
            const auto fired = advance(wheel, target);
            ASSERT_EQ(fired.size(), expected.size()) << step;
            fired_count += fired.size();
            // Grouped by tick, because the order within one tick is unspecified.
            std::multimap<uint64_t, int> actual;
            for (const auto &item : fired) {
                actual.emplace(item.tick, item.value);
            }
            for (auto it = actual.begin(); it != actual.end();) {
                const auto range = actual.equal_range(it->first);
                const auto expected_range = expected.equal_range(it->first);
                std::vector<int> got;
                std::vector<int> want;
                for (auto i = range.first; i != range.second; ++i) {
                    got.push_back(i->second);
                }
                for (auto i = expected_range.first; i != expected_range.second; ++i) {
                    want.push_back(i->second);
                }
                std::ranges::sort(got);
                std::ranges::sort(want);
                ASSERT_EQ(got, want) << step << " tick " << it->first;
                it = range.second;
            }
            break;
        }
        }
        ASSERT_EQ(wheel.get_size(), pending.size()) << step;
        // The next expiry is never after the earliest timer, so a caller that sleeps until it
        // fires nothing late.
        if (pending.empty()) {
            ASSERT_EQ(wheel.get_next_expiry(), std::nullopt) << step;
        } else {
            // The expiry of each pending timer is the first of its (expiry, value) pair.
            const uint64_t earliest = std::ranges::min(
                pending | std::views::values | std::views::keys);
            const auto next = wheel.get_next_expiry();
            ASSERT_TRUE(next.has_value()) << step;
            ASSERT_LE(*next, earliest) << step;
            ASSERT_GT(*next, wheel.get_now()) << step;
        }
    }
    // The operations reached every path, not only full pools or empty wheels.
    EXPECT_GT(fired_count, 1'000U);
    EXPECT_GT(cancelled_count, 1'000U);
}
