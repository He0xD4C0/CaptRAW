// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Deterministic resource-budget planner for the Core BufferStore prototype.
// Inputs are explicit measured values supplied by the platform/runtime layer;
// this pure function does not query the OS, GPU drivers or Electron.
#pragma once

#include <cstdint>

namespace captraw::core {

enum class BudgetStatus : std::uint8_t {
    Ok = 0,
    InvalidArgument = 1,
};

struct BudgetInput {
    // Physical RAM totals/availability measured by the caller.
    std::uint64_t physical_total_bytes = 0;
    std::uint64_t physical_available_bytes = 0;
    // Portion of memory shared with the GPU (0 for fully discrete VRAM).
    std::uint64_t gpu_shared_bytes = 0;
    // Electron/Shell resident usage that must not be consumed by Core caches.
    std::uint64_t electron_rss_bytes = 0;
    // Extra explicit headroom.
    std::uint64_t safety_reserve_bytes = 0;
    // Watermarks as integer percentages of the resulting cache budget.
    // Defaults are prototype policy knobs, not approved production thresholds.
    std::uint8_t high_watermark_percent = 80;
    std::uint8_t low_watermark_percent = 60;
};

struct BudgetPlan {
    std::uint64_t usable_bytes = 0;          // physical_available (validated <= total)
    std::uint64_t reserved_bytes = 0;        // saturating gpu + electron + safety
    std::uint64_t budget_bytes = 0;          // max(usable - reserved, 0)
    std::uint64_t high_watermark_bytes = 0;  // floor(budget * high_percent / 100)
    std::uint64_t low_watermark_bytes = 0;   // floor(budget * low_percent / 100)
};

// Validation: physical_total_bytes > 0; available <= total; high percent in
// 1..100; low percent in 1..high. Invalid input returns InvalidArgument and
// leaves `out` unchanged. Reserved bytes are summed with saturation; if
// reserved >= usable the budget and both watermarks are zero. Percentage
// multiplication is decomposed to avoid uint64 overflow and floors.
[[nodiscard]] BudgetStatus planMemoryBudget(const BudgetInput& input,
                                             BudgetPlan& out) noexcept;

}  // namespace captraw::core
