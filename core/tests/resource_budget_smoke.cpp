// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "resource_budget.hpp"
#include "buffer_store.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace {

namespace fs = std::filesystem;
using captraw::core::BudgetInput;
using captraw::core::BudgetPlan;
using captraw::core::BudgetStatus;
using captraw::core::BufferStore;
using captraw::core::Tier;
using captraw::core::planMemoryBudget;
using captraw::core::Status;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
        }                                                                       \
    } while (false)

#define CHECK_U64(actual, expected)                                             \
    do {                                                                        \
        ++g_checks;                                                             \
        const std::uint64_t actual_ = static_cast<std::uint64_t>(actual);       \
        const std::uint64_t expected_ = static_cast<std::uint64_t>(expected);   \
        if (actual_ != expected_) {                                             \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s == %llu, expected %llu\n",     \
                         __FILE__, __LINE__, #actual,                           \
                         static_cast<unsigned long long>(actual_),              \
                         static_cast<unsigned long long>(expected_));           \
        }                                                                       \
    } while (false)

BudgetPlan sentinelPlan() {
    BudgetPlan p;
    p.usable_bytes = 11;
    p.reserved_bytes = 22;
    p.budget_bytes = 33;
    p.high_watermark_bytes = 44;
    p.low_watermark_bytes = 55;
    return p;
}

bool isSentinel(const BudgetPlan& p) {
    return p.usable_bytes == 11 && p.reserved_bytes == 22 &&
           p.budget_bytes == 33 && p.high_watermark_bytes == 44 &&
           p.low_watermark_bytes == 55;
}

void expectInvalid(const BudgetInput& input) {
    BudgetPlan p = sentinelPlan();
    CHECK(planMemoryBudget(input, p) == BudgetStatus::InvalidArgument);
    CHECK(isSentinel(p));
}

void testValidation() {
    BudgetInput valid;
    valid.physical_total_bytes = 1000;
    valid.physical_available_bytes = 800;
    valid.high_watermark_percent = 80;
    valid.low_watermark_percent = 60;
    BudgetInput bad = valid;
    bad.physical_total_bytes = 0;
    expectInvalid(bad);
    bad = valid;
    bad.physical_available_bytes = 1001;
    expectInvalid(bad);
    bad = valid;
    bad.high_watermark_percent = 0;
    expectInvalid(bad);
    bad = valid;
    bad.high_watermark_percent = 101;
    expectInvalid(bad);
    bad = valid;
    bad.low_watermark_percent = 0;
    expectInvalid(bad);
    bad = valid;
    bad.low_watermark_percent = 81;
    expectInvalid(bad);
    bad = valid;
    bad.low_watermark_percent = 255;
    expectInvalid(bad);
}

void testPlans() {
    {
        BudgetInput in;
        in.physical_total_bytes = 16ULL * (1ULL << 30);
        in.physical_available_bytes = 10ULL * (1ULL << 30);
        in.gpu_shared_bytes = 1ULL * (1ULL << 30);
        in.electron_rss_bytes = 512ULL * (1ULL << 20);
        in.safety_reserve_bytes = 256ULL * (1ULL << 20);
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.usable_bytes, 10737418240ULL);
        CHECK_U64(p.reserved_bytes, 1879048192ULL);
        CHECK_U64(p.budget_bytes, 8858370048ULL);
        CHECK_U64(p.high_watermark_bytes, 7086696038ULL);
        CHECK_U64(p.low_watermark_bytes, 5315022028ULL);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 10000;
        in.physical_available_bytes = 1000;
        in.gpu_shared_bytes = 100;
        in.electron_rss_bytes = 100;
        in.safety_reserve_bytes = 100;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.usable_bytes, 1000);
        CHECK_U64(p.reserved_bytes, 300);
        CHECK_U64(p.budget_bytes, 700);
        CHECK_U64(p.high_watermark_bytes, 560);
        CHECK_U64(p.low_watermark_bytes, 420);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 1000;
        in.physical_available_bytes = 300;
        in.gpu_shared_bytes = 100;
        in.electron_rss_bytes = 100;
        in.safety_reserve_bytes = 100;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.reserved_bytes, 300);
        CHECK_U64(p.budget_bytes, 0);
        CHECK_U64(p.high_watermark_bytes, 0);
        CHECK_U64(p.low_watermark_bytes, 0);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 1000;
        in.physical_available_bytes = 100;
        in.gpu_shared_bytes = UINT64_MAX;
        in.electron_rss_bytes = 1;
        in.safety_reserve_bytes = 2;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.reserved_bytes, UINT64_MAX);
        CHECK_U64(p.budget_bytes, 0);
        CHECK_U64(p.high_watermark_bytes, 0);
        CHECK_U64(p.low_watermark_bytes, 0);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = UINT64_MAX;
        in.physical_available_bytes = UINT64_MAX;
        in.high_watermark_percent = 100;
        in.low_watermark_percent = 1;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.reserved_bytes, 0);
        CHECK_U64(p.budget_bytes, UINT64_MAX);
        CHECK_U64(p.high_watermark_bytes, UINT64_MAX);
        CHECK_U64(p.low_watermark_bytes, 184467440737095516ULL);
        CHECK(p.low_watermark_bytes <= p.high_watermark_bytes);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 100;
        in.physical_available_bytes = 1;
        in.high_watermark_percent = 80;
        in.low_watermark_percent = 60;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.budget_bytes, 1);
        CHECK_U64(p.high_watermark_bytes, 0);
        CHECK_U64(p.low_watermark_bytes, 0);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 100;
        in.physical_available_bytes = 0;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.usable_bytes, 0);
        CHECK_U64(p.budget_bytes, 0);
        CHECK_U64(p.high_watermark_bytes, 0);
        CHECK_U64(p.low_watermark_bytes, 0);
    }
    {
        BudgetInput in;
        in.physical_total_bytes = 1000;
        in.physical_available_bytes = 1000;
        in.high_watermark_percent = 100;
        in.low_watermark_percent = 100;
        BudgetPlan p;
        CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
        CHECK_U64(p.budget_bytes, 1000);
        CHECK_U64(p.high_watermark_bytes, 1000);
        CHECK_U64(p.low_watermark_bytes, 1000);
    }
}

void testBufferStoreIntegration(const fs::path& root) {
    const fs::path spill = root / "resource-budget-spill";
    fs::create_directories(spill);
    BudgetInput in;
    in.physical_total_bytes = 1000;
    in.physical_available_bytes = 1000;
    in.gpu_shared_bytes = 100;
    in.electron_rss_bytes = 100;
    in.safety_reserve_bytes = 100;
    BudgetPlan p;
    CHECK(planMemoryBudget(in, p) == BudgetStatus::Ok);
    BufferStore store(p.budget_bytes, spill);
    CHECK(store.ram_budget_bytes() == 700);
    CHECK(store.set_watermarks(p.high_watermark_bytes,
                               p.low_watermark_bytes) == Status::Ok);
    CHECK(store.high_watermark_bytes() == 560);
    CHECK(store.low_watermark_bytes() == 420);
    const std::vector<std::uint8_t> a(560, 0xAA);
    const std::vector<std::uint8_t> b(200, 0xBB);
    CHECK(store.add("a", Tier::Warm, a.data(), a.size()) == Status::Ok);
    CHECK(store.tier_of("a") == Tier::Warm);
    CHECK(store.add("b", Tier::Warm, b.data(), b.size()) == Status::Ok);
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("b") == Tier::Warm);
    std::vector<std::filesystem::path> cleanup;
    CHECK(store.clear(&cleanup) == Status::Ok);
    CHECK(cleanup.empty());
}

}  // namespace

int main() {
    testValidation();
    testPlans();
    const auto ticks = std::chrono::high_resolution_clock::now()
                           .time_since_epoch()
                           .count();
    const fs::path root =
        fs::temp_directory_path() /
        ("captraw-resource-budget-smoke-" + std::to_string(ticks));
    std::error_code ec;
    fs::create_directories(root, ec);
    CHECK(!ec);
    testBufferStoreIntegration(root);
    ec.clear();
    fs::remove_all(root, ec);
    CHECK(!ec && !fs::exists(root));
    std::printf("captraw_resource_budget_smoke: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
