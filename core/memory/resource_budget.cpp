// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors

#include "resource_budget.hpp"

#include <limits>

namespace captraw::core {
namespace {

std::uint64_t saturatingAdd(std::uint64_t a, std::uint64_t b) noexcept {
    const std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
    return b > max - a ? max : a + b;
}

std::uint64_t percentFloor(std::uint64_t value, std::uint8_t percent) noexcept {
    const std::uint64_t p = percent;
    return (value / 100u) * p + ((value % 100u) * p) / 100u;
}

}  // namespace

BudgetStatus planMemoryBudget(const BudgetInput& input,
                              BudgetPlan& out) noexcept {
    if (input.physical_total_bytes == 0u ||
        input.physical_available_bytes > input.physical_total_bytes ||
        input.high_watermark_percent == 0u ||
        input.high_watermark_percent > 100u ||
        input.low_watermark_percent == 0u ||
        input.low_watermark_percent > input.high_watermark_percent) {
        return BudgetStatus::InvalidArgument;
    }
    BudgetPlan plan;
    plan.usable_bytes = input.physical_available_bytes;
    plan.reserved_bytes = saturatingAdd(
        saturatingAdd(input.gpu_shared_bytes, input.electron_rss_bytes),
        input.safety_reserve_bytes);
    plan.budget_bytes =
        plan.usable_bytes > plan.reserved_bytes
            ? plan.usable_bytes - plan.reserved_bytes
            : 0u;
    plan.high_watermark_bytes =
        percentFloor(plan.budget_bytes, input.high_watermark_percent);
    plan.low_watermark_bytes =
        percentFloor(plan.budget_bytes, input.low_watermark_percent);
    out = plan;
    return BudgetStatus::Ok;
}

}  // namespace captraw::core
