// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Standalone smoke/contract tests for captraw::core::BufferStore.
// CHECK style mirrors lib/tests: no gtest, no third-party dependency.
// Every spill file lives under a unique directory below the OS temp directory
// and is removed before the process exits (also on failure via TempRoot).

#include "buffer_store.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using captraw::core::BufferStore;
using captraw::core::Metrics;
using captraw::core::ReadVisitor;
using captraw::core::Status;
using captraw::core::Tier;
using captraw::core::status_name;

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

#define CHECK_STATUS(expr, expected)                                            \
    do {                                                                        \
        ++g_checks;                                                             \
        const Status actual_status_ = (expr);                                   \
        const Status expected_status_ = (expected);                             \
        if (actual_status_ != expected_status_) {                               \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s returned %s, expected %s\n",   \
                         __FILE__, __LINE__, #expr, status_name(actual_status_),\
                         status_name(expected_status_));                        \
        }                                                                       \
    } while (false)

#define CHECK_EQ_U64(actual, expected)                                          \
    do {                                                                        \
        ++g_checks;                                                             \
        const std::uint64_t actual_u64_ = static_cast<std::uint64_t>(actual);   \
        const std::uint64_t expected_u64_ =                                     \
            static_cast<std::uint64_t>(expected);                               \
        if (actual_u64_ != expected_u64_) {                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: %s == %llu, expected %llu\n", __FILE__,   \
                         __LINE__, #actual,                                     \
                         static_cast<unsigned long long>(actual_u64_),          \
                         static_cast<unsigned long long>(expected_u64_));       \
        }                                                                       \
    } while (false)

Metrics zero_metrics(std::uint64_t budget) {
    Metrics m{};
    m.ram_budget_bytes = budget;
    return m;
}

void expect_metrics_at(const Metrics& actual, const Metrics& expected,
                       const char* label, const char* file, int line) {
    struct Field {
        const char* name;
        std::uint64_t actual;
        std::uint64_t expected;
    };
    const Field fields[] = {
        {"ram_budget_bytes", actual.ram_budget_bytes, expected.ram_budget_bytes},
        {"hot_bytes", actual.hot_bytes, expected.hot_bytes},
        {"warm_bytes", actual.warm_bytes, expected.warm_bytes},
        {"cold_bytes", actual.cold_bytes, expected.cold_bytes},
        {"peak_ram_bytes", actual.peak_ram_bytes, expected.peak_ram_bytes},
        {"peak_cold_bytes", actual.peak_cold_bytes, expected.peak_cold_bytes},
        {"hits", actual.hits, expected.hits},
        {"misses", actual.misses, expected.misses},
        {"promotions", actual.promotions, expected.promotions},
        {"demotions", actual.demotions, expected.demotions},
        {"evictions", actual.evictions, expected.evictions},
        {"eviction_drops", actual.eviction_drops, expected.eviction_drops},
        {"spills", actual.spills, expected.spills},
        {"spill_failures", actual.spill_failures, expected.spill_failures},
        {"readbacks", actual.readbacks, expected.readbacks},
        {"readback_failures", actual.readback_failures,
         expected.readback_failures},
        {"cleanup_failures", actual.cleanup_failures,
         expected.cleanup_failures},
    };
    for (const Field& field : fields) {
        ++g_checks;
        if (field.actual != field.expected) {
            ++g_failures;
            std::fprintf(stderr,
                         "FAIL %s:%d: %s: %s == %llu, expected %llu\n", file,
                         line, label, field.name,
                         static_cast<unsigned long long>(field.actual),
                         static_cast<unsigned long long>(field.expected));
        }
    }
}

#define EXPECT_METRICS(store, expected, label)                                  \
    expect_metrics_at((store).metrics(), (expected), (label), __FILE__,         \
                      __LINE__)

struct Capture {
    int calls = 0;
    std::vector<std::uint8_t> bytes;
};

// Reads key through get() and copies the borrowed view. capture.calls stays 0
// when the visitor is never invoked (miss or error).
Status read_key(BufferStore& store, std::string_view key, Capture& capture) {
    capture.calls = 0;
    capture.bytes.clear();
    return store.get(key, [&capture](const std::uint8_t* data,
                                     std::size_t size) {
        ++capture.calls;
        capture.bytes.assign(data, data + size);
    });
}

void expect_bytes_at(const std::vector<std::uint8_t>& actual,
                     const std::vector<std::uint8_t>& expected,
                     const char* label, const char* file, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: %s: bytes differ (actual %zu, expected %zu)\n",
                     file, line, label, actual.size(), expected.size());
    }
}

#define EXPECT_BYTES(actual, expected, label)                                   \
    expect_bytes_at((actual), (expected), (label), __FILE__, __LINE__)

// Deterministic, non-repeating content so byte-exact checks are meaningful.
std::vector<std::uint8_t> make_pattern(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> out(size);
    std::uint32_t state =
        0x9E3779B9u ^ (static_cast<std::uint32_t>(seed) * 0x85EBCA6Bu);
    for (std::size_t i = 0; i < size; ++i) {
        state = state * 1664525u + 1013904223u;
        const std::uint32_t mixed =
            (state >> 16) ^ (state >> 8) ^ static_cast<std::uint32_t>(seed) ^
            static_cast<std::uint32_t>(i);
        out[i] = static_cast<std::uint8_t>(mixed & 0xFFu);
    }
    return out;
}

struct TempRoot {
    fs::path path;
    TempRoot() {
        const auto ticks = std::chrono::high_resolution_clock::now()
                               .time_since_epoch()
                               .count();
        std::random_device rd;
        const std::uint64_t rnd =
            (static_cast<std::uint64_t>(rd()) << 32) ^
            static_cast<std::uint64_t>(rd());
        char name[160] = {};
        std::snprintf(name, sizeof(name), "captraw-buffer-store-smoke-%llu-%llu",
                      static_cast<unsigned long long>(ticks),
                      static_cast<unsigned long long>(rnd));
        path = fs::temp_directory_path() / name;
        std::error_code ec;
        fs::create_directories(path, ec);
        if (ec) {
            std::fprintf(stderr, "FATAL: cannot create temp root\n");
            std::exit(2);
        }
    }
    ~TempRoot() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempRoot(const TempRoot&) = delete;
    TempRoot& operator=(const TempRoot&) = delete;
};

std::set<fs::path> list_dir(const fs::path& dir) {
    std::set<fs::path> result;
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    const fs::directory_iterator end;
    while (!ec && it != end) {
        result.insert(it->path());
        it.increment(ec);
    }
    return result;
}

std::vector<fs::path> added_entries(const std::set<fs::path>& before,
                                    const std::set<fs::path>& after) {
    std::vector<fs::path> added;
    for (const fs::path& p : after) {
        if (before.find(p) == before.end()) {
            added.push_back(p);
        }
    }
    return added;
}

#define EXPECT_ONE_NEW_FILE(before, after, out_path)                            \
    do {                                                                        \
        const std::vector<fs::path> added_ = added_entries((before), (after));  \
        ++g_checks;                                                             \
        if (added_.size() != 1) {                                               \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: expected exactly one new spill entry, "   \
                         "got %zu\n",                                           \
                         __FILE__, __LINE__, added_.size());                    \
            (out_path) = fs::path();                                            \
        } else {                                                                \
            (out_path) = added_[0];                                             \
            ++g_checks;                                                         \
            std::error_code type_ec_;                                           \
            if (!fs::is_regular_file((out_path), type_ec_)) {                   \
                ++g_failures;                                                   \
                std::fprintf(stderr,                                            \
                             "FAIL %s:%d: new spill entry is not a regular "    \
                             "file\n",                                          \
                             __FILE__, __LINE__);                               \
            }                                                                   \
        }                                                                       \
    } while (false)

std::vector<std::uint8_t> read_file(const fs::path& p) {
    std::vector<std::uint8_t> bytes;
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return bytes;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        return bytes;
    }
    in.seekg(0, std::ios::beg);
    bytes.resize(static_cast<std::size_t>(size));
    if (size > 0) {
        in.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(size));
    }
    return bytes;
}

bool write_file(const fs::path& p, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    if (!bytes.empty()) {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    return static_cast<bool>(out);
}

bool flip_byte(const fs::path& p, std::size_t offset) {
    std::vector<std::uint8_t> bytes = read_file(p);
    if (offset >= bytes.size()) {
        return false;
    }
    bytes[offset] = static_cast<std::uint8_t>(bytes[offset] ^ 0xFFu);
    return write_file(p, bytes);
}

bool is_same_multiset(const std::vector<std::vector<std::uint8_t>>& a,
                      const std::vector<std::vector<std::uint8_t>>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    std::vector<std::vector<std::uint8_t>> left = a;
    std::vector<std::vector<std::uint8_t>> right = b;
    std::sort(left.begin(), left.end());
    std::sort(right.begin(), right.end());
    return left == right;
}

// ---------------------------------------------------------------------------
// 1. Construction, key/size/tier validation, duplicate and budget rejection.
// ---------------------------------------------------------------------------
void test_construction_and_validation(const fs::path& root) {
    const fs::path spill = root / "missing_spill";

    bool threw = false;
    try {
        BufferStore bad(16, fs::path());
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    BufferStore store(64, spill);
    Metrics exp = zero_metrics(64);
    EXPECT_METRICS(store, exp, "fresh store");
    CHECK_EQ_U64(store.ram_budget_bytes(), 64);
    CHECK(!store.contains("k"));
    CHECK(!store.tier_of("k").has_value());
    CHECK(!fs::exists(spill));  // the constructor never creates the directory

    const std::vector<std::string> bad_keys = {
        std::string(),
        std::string(257, 'a'),
        std::string("has space"),
        std::string("a\0b", 3),
        std::string("tab\tkey"),
        std::string(1, '\x80'),
    };
    const std::vector<std::uint8_t> one = {0x11};
    Capture capture;
    for (const std::string& key : bad_keys) {
        CHECK_STATUS(store.add(key, Tier::Warm, one.data(), one.size()),
                     Status::InvalidKey);
        CHECK_STATUS(store.add(key, Tier::Hot, one.data(), one.size()),
                     Status::InvalidKey);
        CHECK_STATUS(store.add(key, Tier::Cold, one.data(), one.size()),
                     Status::InvalidKey);
        CHECK_STATUS(store.get(key, [](const std::uint8_t*, std::size_t) {}),
                     Status::InvalidKey);
        CHECK_STATUS(store.promote(key, Tier::Warm), Status::InvalidKey);
        CHECK_STATUS(store.demote(key), Status::InvalidKey);
        CHECK_STATUS(store.release(key), Status::InvalidKey);
        CHECK_STATUS(store.remove(key), Status::InvalidKey);
        CHECK(!store.contains(key));
        CHECK(!store.tier_of(key).has_value());
    }
    EXPECT_METRICS(store, exp, "invalid keys changed nothing");

    CHECK_STATUS(store.add("zero", Tier::Warm, one.data(), 0),
                 Status::EmptyBuffer);
    CHECK_STATUS(store.add("zero", Tier::Hot, nullptr, 0), Status::EmptyBuffer);
    CHECK_STATUS(store.add("zero", Tier::Cold, one.data(), 0),
                 Status::EmptyBuffer);
    CHECK_STATUS(store.add("null", Tier::Warm, nullptr, 1),
                 Status::InvalidArgument);
    CHECK_STATUS(store.add("tier", static_cast<Tier>(3), one.data(), one.size()),
                 Status::InvalidArgument);
    EXPECT_METRICS(store, exp, "argument validation changed nothing");

    const std::vector<std::uint8_t> a = {1, 2, 3, 4};
    CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
    CHECK(store.contains("a"));
    CHECK(store.tier_of("a") == Tier::Warm);
    exp.warm_bytes = 4;
    exp.peak_ram_bytes = 4;
    EXPECT_METRICS(store, exp, "first warm entry");

    // Duplicate is checked after EmptyBuffer/null/tier validation.
    CHECK_STATUS(store.add("a", Tier::Warm, one.data(), 0), Status::EmptyBuffer);
    CHECK_STATUS(store.add("a", Tier::Warm, nullptr, 3),
                 Status::InvalidArgument);
    CHECK_STATUS(store.add("a", static_cast<Tier>(9), one.data(), one.size()),
                 Status::InvalidArgument);
    CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()),
                 Status::DuplicateKey);
    CHECK_STATUS(store.add("a", Tier::Hot, a.data(), a.size()),
                 Status::DuplicateKey);
    CHECK_STATUS(store.add("a", Tier::Cold, a.data(), a.size()),
                 Status::DuplicateKey);

    // A single entry larger than the whole budget is rejected in every tier,
    // before any allocation or spill-directory access.
    const std::vector<std::uint8_t> big(65, 0x5A);
    CHECK_STATUS(store.add("big", Tier::Warm, big.data(), big.size()),
                 Status::BudgetExhausted);
    CHECK_STATUS(store.add("big", Tier::Hot, big.data(), big.size()),
                 Status::BudgetExhausted);
    CHECK_STATUS(store.add("big", Tier::Cold, big.data(), big.size()),
                 Status::BudgetExhausted);
    CHECK(!store.contains("big"));
    EXPECT_METRICS(store, exp, "duplicate/oversize rejected");
    CHECK(!fs::exists(spill));

    ReadVisitor empty;
    CHECK_STATUS(store.get("a", empty), Status::InvalidArgument);
    EXPECT_METRICS(store, exp, "empty visitor is not a hit");
    CHECK_STATUS(store.get("missing", [](const std::uint8_t*, std::size_t) {}),
                 Status::NotFound);
    exp.misses = 1;
    EXPECT_METRICS(store, exp, "get miss");
    CHECK_STATUS(store.get(std::string(), empty), Status::InvalidKey);
    CHECK_STATUS(store.get("has space", [](const std::uint8_t*, std::size_t) {}),
                 Status::InvalidKey);
    EXPECT_METRICS(store, exp, "invalid get did not add a miss");

    CHECK_STATUS(read_key(store, "a", capture), Status::Ok);
    CHECK_EQ_U64(capture.calls, 1);
    EXPECT_BYTES(capture.bytes, a, "warm get");
    std::size_t visited = 0;
    CHECK_STATUS(store.get("a",
                           [&visited](const std::uint8_t* data,
                                      std::size_t size) {
                               ++visited;
                               CHECK(data != nullptr);
                               CHECK_EQ_U64(size, 4);
                           }),
                 Status::Ok);
    CHECK_EQ_U64(visited, 1);
    exp.hits = 2;
    EXPECT_METRICS(store, exp, "two warm hits");
    CHECK_EQ_U64(capture.calls, 1);  // earlier capture was not disturbed

    CHECK_STATUS(store.promote("missing", Tier::Warm), Status::NotFound);
    CHECK_STATUS(store.promote("a", Tier::Cold), Status::InvalidArgument);
    CHECK_STATUS(store.promote("a", Tier::Hot), Status::InvalidState);
    CHECK_STATUS(store.demote("a"), Status::SpillDirUnavailable);
    exp.spill_failures = 1;
    EXPECT_METRICS(store, exp, "demote with missing spill dir");
    CHECK(store.tier_of("a") == Tier::Warm);
    CHECK(!fs::exists(spill));
    CHECK_STATUS(store.release("a"), Status::InvalidState);
    CHECK_STATUS(store.remove("a"), Status::Ok);
    CHECK(!store.contains("a"));
    CHECK_STATUS(store.remove("a"), Status::NotFound);
    exp.warm_bytes = 0;
    EXPECT_METRICS(store, exp, "remove frees warm entry");

    // 256 bytes is the inclusive maximum key length.
    const std::string max_key(256, 'k');
    CHECK_STATUS(store.add(max_key, Tier::Warm, one.data(), one.size()),
                 Status::Ok);
    CHECK(store.contains(max_key));
    CHECK_STATUS(store.remove(max_key), Status::Ok);
    CHECK(!store.contains(max_key));
    CHECK(!fs::exists(spill));
}

// ---------------------------------------------------------------------------
// 2. Explicit tier transitions: warm -> cold, cold -> warm/hot, direct cold add.
// ---------------------------------------------------------------------------
void test_explicit_transitions(const fs::path& root) {
    const fs::path spill = root / "t2-spill";
    fs::create_directories(spill);
    BufferStore store(64, spill);
    const std::vector<std::uint8_t> a = make_pattern(24, 0x11);
    const std::vector<std::uint8_t> c = make_pattern(16, 0x22);
    Capture capture;

    Metrics exp = zero_metrics(64);
    CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
    exp.warm_bytes = 24;
    exp.peak_ram_bytes = 24;
    EXPECT_METRICS(store, exp, "warm add");

    CHECK_STATUS(store.demote("a"), Status::Ok);
    exp.warm_bytes = 0;
    exp.cold_bytes = 24;
    exp.peak_cold_bytes = 24;
    exp.demotions = 1;
    exp.spills = 1;
    EXPECT_METRICS(store, exp, "explicit demote");
    CHECK(store.tier_of("a") == Tier::Cold);
    {
        const std::set<fs::path> entries = list_dir(spill);
        CHECK_EQ_U64(entries.size(), 1);
        if (entries.size() == 1) {
            const fs::path& file = *entries.begin();
            CHECK(file.parent_path() == spill);
            const std::vector<std::uint8_t> on_disk = read_file(file);
            EXPECT_BYTES(on_disk, a, "spill payload is the raw entry bytes");
        }
    }
    CHECK_STATUS(store.demote("a"), Status::InvalidState);
    EXPECT_METRICS(store, exp, "demote of cold is InvalidState");

    CHECK_STATUS(read_key(store, "a", capture), Status::Ok);
    CHECK_EQ_U64(capture.calls, 1);
    EXPECT_BYTES(capture.bytes, a, "cold readback via get");
    exp.hits = 1;
    exp.promotions = 1;
    exp.readbacks = 1;
    exp.warm_bytes = 24;
    exp.cold_bytes = 0;
    EXPECT_METRICS(store, exp, "get promotes cold to warm");
    CHECK(store.tier_of("a") == Tier::Warm);
    CHECK(list_dir(spill).empty());

    CHECK_STATUS(store.demote("a"), Status::Ok);
    exp.demotions = 2;
    exp.spills = 2;
    exp.warm_bytes = 0;
    exp.cold_bytes = 24;
    EXPECT_METRICS(store, exp, "second demote");
    CHECK(list_dir(spill).size() == 1);

    CHECK_STATUS(store.promote("a", Tier::Cold), Status::InvalidArgument);
    EXPECT_METRICS(store, exp, "promote to Cold is InvalidArgument");
    CHECK_STATUS(store.promote("a", Tier::Hot), Status::Ok);
    exp.promotions = 2;
    exp.readbacks = 2;
    exp.hot_bytes = 24;
    exp.cold_bytes = 0;
    EXPECT_METRICS(store, exp, "promote to hot pins");
    CHECK(store.tier_of("a") == Tier::Hot);
    CHECK(list_dir(spill).empty());
    CHECK_STATUS(store.promote("a", Tier::Warm), Status::InvalidState);

    CHECK_STATUS(read_key(store, "a", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "hot get");
    exp.hits = 2;  // first cold->warm get + this hot get
    CHECK_STATUS(store.release("a"), Status::Ok);
    CHECK(store.tier_of("a") == Tier::Warm);
    exp.hot_bytes = 0;
    exp.warm_bytes = 24;
    EXPECT_METRICS(store, exp, "release hot -> warm");
    CHECK_STATUS(store.release("a"), Status::InvalidState);
    CHECK_STATUS(store.promote("missing", Tier::Warm), Status::NotFound);

    CHECK_STATUS(store.add("c", Tier::Cold, c.data(), c.size()), Status::Ok);
    exp.cold_bytes = 16;
    exp.spills = 3;
    EXPECT_METRICS(store, exp, "direct cold add");
    CHECK(store.tier_of("c") == Tier::Cold);
    CHECK(list_dir(spill).size() == 1);

    CHECK_STATUS(read_key(store, "c", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, c, "direct cold get");
    exp.hits = 3;
    exp.promotions = 3;
    exp.readbacks = 3;
    exp.warm_bytes = 40;
    exp.cold_bytes = 0;
    exp.peak_ram_bytes = 40;
    EXPECT_METRICS(store, exp, "direct cold get promotes to warm");
    CHECK(list_dir(spill).empty());
}

// ---------------------------------------------------------------------------
// 3. LRU budget eviction, spill under pressure, cold reload and full readback.
// ---------------------------------------------------------------------------
void test_lru_eviction(const fs::path& root) {
    const fs::path spill = root / "t3-spill";
    fs::create_directories(spill);
    BufferStore store(60, spill);
    const std::vector<std::uint8_t> a = make_pattern(20, 0xA1);
    const std::vector<std::uint8_t> b = make_pattern(20, 0xB2);
    const std::vector<std::uint8_t> c = make_pattern(20, 0xC3);
    const std::vector<std::uint8_t> d = make_pattern(20, 0xD4);
    const std::vector<std::uint8_t> e = make_pattern(20, 0xE5);
    const std::vector<std::uint8_t> f = make_pattern(20, 0xF6);
    Capture capture;
    Metrics exp = zero_metrics(60);

    CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
    CHECK_STATUS(store.add("b", Tier::Warm, b.data(), b.size()), Status::Ok);
    CHECK_STATUS(store.add("c", Tier::Warm, c.data(), c.size()), Status::Ok);
    exp.warm_bytes = 60;
    exp.peak_ram_bytes = 60;
    EXPECT_METRICS(store, exp, "three warm entries fill budget");

    CHECK_STATUS(read_key(store, "a", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "touch a");
    exp.hits = 1;
    // LRU order is now b (oldest), c, a.
    CHECK_STATUS(store.add("d", Tier::Warm, d.data(), d.size()), Status::Ok);
    exp.demotions = 1;
    exp.evictions = 1;
    exp.spills = 1;
    exp.cold_bytes = 20;
    exp.peak_cold_bytes = 20;
    EXPECT_METRICS(store, exp, "d evicts b to cold");
    CHECK(store.tier_of("b") == Tier::Cold);
    CHECK(store.tier_of("a") == Tier::Warm);
    CHECK(store.tier_of("c") == Tier::Warm);
    CHECK(store.tier_of("d") == Tier::Warm);

    CHECK_STATUS(store.add("e", Tier::Warm, e.data(), e.size()), Status::Ok);
    exp.demotions = 2;
    exp.evictions = 2;
    exp.spills = 2;
    exp.cold_bytes = 40;
    exp.peak_cold_bytes = 40;
    EXPECT_METRICS(store, exp, "e evicts c to cold");
    CHECK(store.tier_of("c") == Tier::Cold);

    CHECK_STATUS(read_key(store, "b", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, b, "cold b readback");
    // Loading b evicts the LRU warm entry a to cold.
    exp.hits = 2;
    exp.promotions = 1;
    exp.readbacks = 1;
    exp.evictions = 3;
    exp.demotions = 3;
    exp.spills = 3;
    exp.cold_bytes = 40;  // c (20) + a (20)
    EXPECT_METRICS(store, exp, "cold readback of b evicts a");
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("b") == Tier::Warm);
    CHECK(store.tier_of("c") == Tier::Cold);
    CHECK(store.tier_of("d") == Tier::Warm);
    CHECK(store.tier_of("e") == Tier::Warm);

    CHECK_STATUS(read_key(store, "c", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, c, "cold c readback");
    // Loading c evicts the LRU warm entry d to cold.
    exp.hits = 3;
    exp.promotions = 2;
    exp.readbacks = 2;
    exp.evictions = 4;
    exp.demotions = 4;
    exp.spills = 4;
    exp.cold_bytes = 40;  // a (20) + d (20)
    EXPECT_METRICS(store, exp, "cold readback of c evicts d");
    CHECK(store.tier_of("d") == Tier::Cold);

    CHECK_STATUS(store.add("f", Tier::Warm, f.data(), f.size()), Status::Ok);
    exp.demotions = 5;
    exp.evictions = 5;
    exp.spills = 5;
    exp.cold_bytes = 60;  // a + d + e
    exp.peak_cold_bytes = 60;
    EXPECT_METRICS(store, exp, "f evicts e to cold");
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("d") == Tier::Cold);
    CHECK(store.tier_of("e") == Tier::Cold);
    CHECK(store.tier_of("b") == Tier::Warm);
    CHECK(store.tier_of("c") == Tier::Warm);
    CHECK(store.tier_of("f") == Tier::Warm);

    {
        const std::set<fs::path> entries = list_dir(spill);
        CHECK_EQ_U64(entries.size(), 3);
        std::vector<std::vector<std::uint8_t>> on_disk;
        for (const fs::path& file : entries) {
            on_disk.push_back(read_file(file));
        }
        const std::vector<std::vector<std::uint8_t>> expected = {a, d, e};
        CHECK(is_same_multiset(on_disk, expected));
    }

    // Every original byte is recoverable, and RAM never exceeds the budget.
    const std::pair<const char*, const std::vector<std::uint8_t>*> keys[] = {
        {"a", &a}, {"b", &b}, {"c", &c}, {"d", &d}, {"e", &e}, {"f", &f}};
    for (const auto& item : keys) {
        CHECK_STATUS(read_key(store, item.first, capture), Status::Ok);
        CHECK_EQ_U64(capture.calls, 1);
        EXPECT_BYTES(capture.bytes, *item.second,
                     "full readback byte-identical");
        const Metrics m = store.metrics();
        CHECK(m.hot_bytes + m.warm_bytes <= 60);
        CHECK_EQ_U64(m.warm_bytes + m.hot_bytes, 60);
    }
    Metrics final_exp = zero_metrics(60);
    final_exp.hot_bytes = 0;
    final_exp.warm_bytes = 60;
    final_exp.cold_bytes = 60;
    final_exp.peak_ram_bytes = 60;
    final_exp.peak_cold_bytes = 60;
    final_exp.hits = 9;
    final_exp.promotions = 8;
    final_exp.demotions = 11;
    final_exp.evictions = 11;
    final_exp.spills = 11;
    final_exp.readbacks = 8;
    EXPECT_METRICS(store, final_exp, "LRU final state");
    CHECK(list_dir(spill).size() == 3);
}

// ---------------------------------------------------------------------------
// 4. Hot entries are pinned: budget pressure cannot evict/demote them, and an
//    infeasible request fails before evicting anything.
// ---------------------------------------------------------------------------
void test_hot_pinning_and_pressure(const fs::path& root) {
    const fs::path spill = root / "t4-spill";
    fs::create_directories(spill);
    BufferStore store(60, spill);
    const std::vector<std::uint8_t> h = make_pattern(40, 0x51);
    const std::vector<std::uint8_t> w = make_pattern(20, 0x52);
    const std::vector<std::uint8_t> x = make_pattern(30, 0x53);
    const std::vector<std::uint8_t> y = make_pattern(20, 0x54);
    const std::vector<std::uint8_t> z = make_pattern(30, 0x55);
    const std::vector<std::uint8_t> t = make_pattern(20, 0x56);
    Capture capture;

    CHECK_STATUS(store.add("H", Tier::Hot, h.data(), h.size()), Status::Ok);
    Metrics exp = zero_metrics(60);
    exp.hot_bytes = 40;
    exp.peak_ram_bytes = 40;
    EXPECT_METRICS(store, exp, "hot add");
    CHECK(store.tier_of("H") == Tier::Hot);

    // Only 20 bytes are free and there is no warm entry to sacrifice.
    CHECK_STATUS(store.add("X", Tier::Warm, x.data(), x.size()),
                 Status::BudgetExhausted);
    exp.hits = 0;
    EXPECT_METRICS(store, exp, "hot pin blocks over-budget add");
    CHECK(!store.contains("X"));
    CHECK(list_dir(spill).empty());

    CHECK_STATUS(store.add("W", Tier::Warm, w.data(), w.size()), Status::Ok);
    exp.warm_bytes = 20;
    exp.peak_ram_bytes = 60;
    EXPECT_METRICS(store, exp, "W fills the remaining space");

    CHECK_STATUS(store.add("T", Tier::Warm, t.data(), t.size()), Status::Ok);
    exp.warm_bytes = 20;  // W evicted, T inserted
    exp.cold_bytes = 20;
    exp.peak_cold_bytes = 20;
    exp.demotions = 1;
    exp.evictions = 1;
    exp.spills = 1;
    EXPECT_METRICS(store, exp, "T evicts W, never hot H");
    CHECK(store.tier_of("W") == Tier::Cold);
    CHECK(store.tier_of("H") == Tier::Hot);
    CHECK(store.tier_of("T") == Tier::Warm);

    CHECK_STATUS(read_key(store, "H", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, h, "hot H readable");
    exp.hits = 1;
    EXPECT_METRICS(store, exp, "get on hot");

    CHECK_STATUS(store.add("Y", Tier::Warm, y.data(), y.size()), Status::Ok);
    exp.cold_bytes = 40;  // W + T
    exp.peak_cold_bytes = 40;
    exp.demotions = 2;
    exp.evictions = 2;
    exp.spills = 2;
    EXPECT_METRICS(store, exp, "Y evicts T to cold");
    CHECK(store.tier_of("T") == Tier::Cold);

    // Infeasible even after evicting every warm entry: H (40) stays pinned.
    // The rejection must not have evicted Y as a side effect.
    CHECK_STATUS(store.add("Z", Tier::Warm, z.data(), z.size()),
                 Status::BudgetExhausted);
    CHECK_STATUS(store.add("X", Tier::Warm, x.data(), x.size()),
                 Status::BudgetExhausted);
    EXPECT_METRICS(store, exp, "infeasible adds are no-ops");
    CHECK(store.tier_of("Y") == Tier::Warm);
    CHECK(store.tier_of("W") == Tier::Cold);
    CHECK(store.tier_of("T") == Tier::Cold);
    CHECK(!store.contains("Z"));
    CHECK(!store.contains("X"));

    CHECK_STATUS(store.release("H"), Status::Ok);
    CHECK(store.tier_of("H") == Tier::Warm);
    exp.hot_bytes = 0;
    exp.warm_bytes = 60;
    EXPECT_METRICS(store, exp, "release only changes tier");

    // After release, H is evictable like any warm entry. Adding X (30) needs
    // 30 bytes: LRU warm entries Y (20) and H (40) are both spilled to cold.
    CHECK_STATUS(store.add("X", Tier::Warm, x.data(), x.size()), Status::Ok);
    exp.warm_bytes = 30;
    exp.cold_bytes = 100;  // W + T + Y + H
    exp.peak_cold_bytes = 100;
    exp.demotions = 4;
    exp.evictions = 4;
    exp.spills = 4;
    EXPECT_METRICS(store, exp, "released hot entry is evictable");
    CHECK(store.tier_of("H") == Tier::Cold);
    CHECK(store.tier_of("Y") == Tier::Cold);
    CHECK(store.tier_of("X") == Tier::Warm);
    CHECK(!store.contains("Z"));
    {
        const std::set<fs::path> entries = list_dir(spill);
        CHECK_EQ_U64(entries.size(), 4);
        std::vector<std::vector<std::uint8_t>> on_disk;
        for (const fs::path& file : entries) {
            on_disk.push_back(read_file(file));
        }
        const std::vector<std::vector<std::uint8_t>> expected = {w, t, y, h};
        CHECK(is_same_multiset(on_disk, expected));
    }

    const std::pair<const char*, const std::vector<std::uint8_t>*> keys[] = {
        {"H", &h}, {"W", &w}, {"T", &t}, {"X", &x}, {"Y", &y}};
    for (const auto& item : keys) {
        CHECK_STATUS(read_key(store, item.first, capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, *item.second, "readback after pin release");
        const Metrics m = store.metrics();
        CHECK(m.hot_bytes + m.warm_bytes <= 60);
    }
}

// ---------------------------------------------------------------------------
// 5. Missing spill directory: explicit demote fails without changing the warm
//    entry; pressure eviction drops only the failed victim; recovery works.
// ---------------------------------------------------------------------------
void test_missing_spill_dir_and_recovery(const fs::path& root) {
    const fs::path spill = root / "t5-spill-not-there";
    BufferStore store(40, spill);
    const std::vector<std::uint8_t> a = make_pattern(20, 0x61);
    const std::vector<std::uint8_t> b = make_pattern(20, 0x62);
    const std::vector<std::uint8_t> c = make_pattern(20, 0x63);
    const std::vector<std::uint8_t> d = make_pattern(20, 0x64);
    const std::vector<std::uint8_t> e = make_pattern(20, 0x65);
    Capture capture;
    Metrics exp = zero_metrics(40);

    CHECK_STATUS(store.add("A", Tier::Warm, a.data(), a.size()), Status::Ok);
    CHECK_STATUS(store.add("B", Tier::Warm, b.data(), b.size()), Status::Ok);
    exp.warm_bytes = 40;
    exp.peak_ram_bytes = 40;
    CHECK_STATUS(read_key(store, "A", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "A warm read");
    exp.hits = 1;
    EXPECT_METRICS(store, exp, "warm-only works without a spill dir");
    CHECK(!fs::exists(spill));

    CHECK_STATUS(store.demote("A"), Status::SpillDirUnavailable);
    exp.spill_failures = 1;
    EXPECT_METRICS(store, exp, "failed explicit demote");
    CHECK(store.tier_of("A") == Tier::Warm);
    CHECK(!fs::exists(spill));

    // B is the LRU warm entry. Its spill fails, so B is dropped; the add of C
    // still succeeds and nothing is counted as cold/spilled.
    CHECK_STATUS(store.add("C", Tier::Warm, c.data(), c.size()), Status::Ok);
    exp.evictions = 1;
    exp.eviction_drops = 1;
    exp.spill_failures = 2;
    EXPECT_METRICS(store, exp, "pressure eviction drops failed victim");
    CHECK(!store.contains("B"));
    CHECK(store.tier_of("A") == Tier::Warm);
    CHECK(store.tier_of("C") == Tier::Warm);
    CHECK(!fs::exists(spill));

    CHECK_STATUS(read_key(store, "B", capture), Status::NotFound);
    CHECK_EQ_U64(capture.calls, 0);
    exp.misses = 1;
    CHECK_STATUS(read_key(store, "A", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "A survived failed eviction");
    exp.hits = 2;
    EXPECT_METRICS(store, exp, "A intact after B was dropped");

    std::error_code ec;
    CHECK(fs::create_directories(spill, ec));
    CHECK(!ec);

    CHECK_STATUS(store.demote("A"), Status::Ok);
    exp.demotions = 1;
    exp.spills = 1;
    exp.warm_bytes = 20;
    exp.cold_bytes = 20;
    exp.peak_cold_bytes = 20;
    EXPECT_METRICS(store, exp, "retry after creating spill dir");
    CHECK(store.tier_of("A") == Tier::Cold);
    CHECK(list_dir(spill).size() == 1);

    // D fits in the space freed by demoting A (C is warm, A is cold).
    CHECK_STATUS(store.add("D", Tier::Warm, d.data(), d.size()), Status::Ok);
    exp.warm_bytes = 40;
    EXPECT_METRICS(store, exp, "D fits next to C");

    // Adding E evicts the LRU warm entry C; this time the spill succeeds.
    CHECK_STATUS(store.add("E", Tier::Warm, e.data(), e.size()), Status::Ok);
    exp.evictions = 2;
    exp.demotions = 2;
    exp.spills = 2;
    exp.cold_bytes = 40;
    exp.peak_cold_bytes = 40;
    EXPECT_METRICS(store, exp, "E evicts C to cold");
    CHECK(store.tier_of("C") == Tier::Cold);
    CHECK(store.tier_of("D") == Tier::Warm);
    CHECK(store.tier_of("E") == Tier::Warm);

    // RAM is full (C + D, both warm), so loading cold A evicts LRU warm D.
    CHECK_STATUS(read_key(store, "A", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "A readback");
    exp.hits = 3;
    exp.promotions = 1;
    exp.readbacks = 1;
    exp.evictions = 3;
    exp.demotions = 3;
    exp.spills = 3;
    exp.warm_bytes = 40;
    exp.cold_bytes = 40;  // C + D
    EXPECT_METRICS(store, exp, "A load evicts D");
    CHECK(store.tier_of("C") == Tier::Cold);
    CHECK(store.tier_of("D") == Tier::Cold);

    CHECK_STATUS(read_key(store, "C", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, c, "C readback");
    exp.hits = 4;
    exp.promotions = 2;
    exp.readbacks = 2;
    exp.evictions = 4;
    exp.demotions = 4;
    exp.spills = 4;
    exp.warm_bytes = 40;
    exp.cold_bytes = 40;  // D + E
    EXPECT_METRICS(store, exp, "C load evicts E");
    CHECK(store.tier_of("E") == Tier::Cold);

    CHECK_STATUS(read_key(store, "D", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, d, "D readback");
    exp.hits = 5;
    exp.promotions = 3;
    exp.readbacks = 3;
    exp.evictions = 5;
    exp.demotions = 5;
    exp.spills = 5;
    exp.cold_bytes = 40;  // E + A
    EXPECT_METRICS(store, exp, "D load evicts A");
    CHECK(store.tier_of("A") == Tier::Cold);
    CHECK(store.tier_of("E") == Tier::Cold);

    CHECK_STATUS(read_key(store, "E", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, e, "E readback");
    exp.hits = 6;
    exp.promotions = 4;
    exp.readbacks = 4;
    exp.evictions = 6;
    exp.demotions = 6;
    exp.spills = 6;
    exp.cold_bytes = 40;  // A + C
    EXPECT_METRICS(store, exp, "E load evicts C");
    CHECK(store.tier_of("A") == Tier::Cold);
    CHECK(store.tier_of("C") == Tier::Cold);

    const std::pair<const char*, const std::vector<std::uint8_t>*> keys[] = {
        {"A", &a}, {"C", &c}, {"D", &d}, {"E", &e}};
    for (const auto& item : keys) {
        CHECK_STATUS(read_key(store, item.first, capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, *item.second, "recovered data intact");
    }
    // Each of the four cold loads above evicted one warm entry again: the
    // final state stays at 40 warm + 40 cold bytes, with two spill files.
    Metrics final_exp = zero_metrics(40);
    final_exp.warm_bytes = 40;
    final_exp.cold_bytes = 40;
    final_exp.peak_ram_bytes = 40;
    final_exp.peak_cold_bytes = 40;
    final_exp.hits = 10;
    final_exp.misses = 1;
    final_exp.promotions = 8;
    final_exp.demotions = 10;
    final_exp.evictions = 10;
    final_exp.eviction_drops = 1;
    final_exp.spills = 10;
    final_exp.spill_failures = 2;
    final_exp.readbacks = 8;
    EXPECT_METRICS(store, final_exp, "missing-dir recovery final state");
    CHECK(list_dir(spill).size() == 2);
}

// ---------------------------------------------------------------------------
// 6. Deterministic spill write faults (before any byte, after partial bytes,
//    and after the full payload): nothing is counted as spilled, no partial
//    file survives, and warm entries / other cold entries are preserved.
// ---------------------------------------------------------------------------
struct FaultState {
    int calls = 0;
    int trigger_at = -1;
    std::uint64_t fault_after = 0;
    fs::path last_path;
    std::uint64_t last_size = 0;
};

BufferStore::SpillFaultHook make_fault_hook(FaultState* state) {
    return [state](const fs::path& path,
                   std::uint64_t size) -> std::optional<std::uint64_t> {
        ++state->calls;
        state->last_path = path;
        state->last_size = size;
        if (state->trigger_at >= 0 && state->calls == state->trigger_at) {
            return state->fault_after;
        }
        return std::nullopt;
    };
}

void test_spill_write_faults(const fs::path& root) {
    const fs::path spill = root / "t6-spill";
    fs::create_directories(spill);

    // 6a: direct cold add with injected write failures is atomic.
    {
        BufferStore store(64, spill);
        FaultState state;
        store.set_spill_fault_hook(make_fault_hook(&state));
        const std::vector<std::uint8_t> a = make_pattern(10, 0x71);
        Capture capture;
        Metrics exp = zero_metrics(64);

        state.trigger_at = state.calls + 1;
        state.fault_after = 4;  // write 4 bytes, then fail
        CHECK_STATUS(store.add("c", Tier::Cold, a.data(), a.size()),
                     Status::IoError);
        CHECK_EQ_U64(state.last_size, 10);
        CHECK(state.last_path.parent_path() == spill);
        exp.spill_failures = 1;
        EXPECT_METRICS(store, exp, "partial cold add write failed");
        CHECK(!store.contains("c"));
        CHECK(list_dir(spill).empty());

        state.trigger_at = state.calls + 1;
        state.fault_after = 10;  // full payload written, then failure reported
        CHECK_STATUS(store.add("c", Tier::Cold, a.data(), a.size()),
                     Status::IoError);
        exp.spill_failures = 2;
        EXPECT_METRICS(store, exp, "full-length fault still fails and cleans up");
        CHECK(!store.contains("c"));
        CHECK(list_dir(spill).empty());
        CHECK(!state.last_path.empty());

        state.trigger_at = -1;
        CHECK_STATUS(store.add("c", Tier::Cold, a.data(), a.size()), Status::Ok);
        exp.cold_bytes = 10;
        exp.peak_cold_bytes = 10;
        exp.spills = 1;
        EXPECT_METRICS(store, exp, "cold add retry succeeds");
        CHECK(list_dir(spill).size() == 1);
        CHECK_STATUS(read_key(store, "c", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, a, "retry payload matches");
        exp.cold_bytes = 0;
        exp.warm_bytes = 10;
        exp.peak_ram_bytes = 10;
        exp.hits = 1;
        exp.promotions = 1;
        exp.readbacks = 1;
        EXPECT_METRICS(store, exp, "retry readback");
        CHECK(list_dir(spill).empty());
    }

    // 6b: explicit demote failure preserves the warm entry and other cold rows.
    {
        BufferStore store(64, spill);
        FaultState state;
        store.set_spill_fault_hook(make_fault_hook(&state));
        const std::vector<std::uint8_t> a = make_pattern(10, 0x72);
        const std::vector<std::uint8_t> b = make_pattern(12, 0x73);
        const std::vector<std::uint8_t> c = make_pattern(9, 0x74);
        const std::vector<std::uint8_t> d = make_pattern(7, 0x75);
        Capture capture;
        Metrics exp = zero_metrics(64);

        CHECK_STATUS(store.add("c0", Tier::Cold, a.data(), a.size()), Status::Ok);
        exp.cold_bytes = 10;
        exp.peak_cold_bytes = 10;
        exp.spills = 1;
        CHECK_STATUS(store.add("w0", Tier::Warm, b.data(), b.size()), Status::Ok);
        CHECK_STATUS(store.add("w1", Tier::Warm, c.data(), c.size()), Status::Ok);
        exp.warm_bytes = 21;
        exp.peak_ram_bytes = 21;
        const std::set<fs::path> before_fault = list_dir(spill);
        CHECK_EQ_U64(before_fault.size(), 1);

        state.trigger_at = state.calls + 1;
        state.fault_after = 5;
        CHECK_STATUS(store.demote("w0"), Status::IoError);
        CHECK_EQ_U64(state.last_size, 12);
        CHECK(state.last_path.parent_path() == spill);
        exp.spill_failures = 1;
        EXPECT_METRICS(store, exp, "failed explicit demote keeps warm w0");
        CHECK(store.tier_of("w0") == Tier::Warm);
        CHECK(store.tier_of("c0") == Tier::Cold);
        CHECK(list_dir(spill) == before_fault);
        CHECK_EQ_U64(read_file(*before_fault.begin()).size(), 10);

        CHECK_STATUS(read_key(store, "w0", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, b, "w0 intact after failed demote");
        CHECK_STATUS(read_key(store, "c0", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, a, "existing cold c0 still readable");
        exp.hits = 2;
        exp.promotions = 1;
        exp.readbacks = 1;
        exp.warm_bytes = 31;
        exp.cold_bytes = 0;
        exp.peak_ram_bytes = 31;
        EXPECT_METRICS(store, exp, "entries intact after failed demote");
        CHECK(list_dir(spill).empty());

        CHECK_STATUS(store.add("c1", Tier::Cold, d.data(), d.size()), Status::Ok);
        exp.cold_bytes = 7;
        exp.spills = 2;

        state.trigger_at = -1;
        CHECK_STATUS(store.demote("w0"), Status::Ok);
        exp.demotions = 1;
        exp.spills = 3;
        exp.warm_bytes = 19;
        exp.cold_bytes = 19;
        exp.peak_cold_bytes = 19;
        EXPECT_METRICS(store, exp, "demote retry succeeds");
        CHECK(list_dir(spill).size() == 2);

        CHECK_STATUS(read_key(store, "w0", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, b, "w0 readback after retry");
        CHECK_STATUS(read_key(store, "c1", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, d, "c1 readback");
        CHECK_STATUS(read_key(store, "w1", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, c, "untouched w1 readback");
        exp.hits = 5;
        exp.promotions = 3;
        exp.readbacks = 3;
        exp.warm_bytes = 38;
        exp.cold_bytes = 0;
        exp.peak_ram_bytes = 38;
        EXPECT_METRICS(store, exp, "all data verified after retry");
    }

    // 6c: pressure eviction with a partial write drops only the victim.
    {
        BufferStore store(30, spill);
        FaultState state;
        store.set_spill_fault_hook(make_fault_hook(&state));
        const std::vector<std::uint8_t> a = make_pattern(12, 0x76);
        const std::vector<std::uint8_t> b = make_pattern(12, 0x77);
        const std::vector<std::uint8_t> c = make_pattern(10, 0x78);
        const std::vector<std::uint8_t> d = make_pattern(6, 0x79);
        Capture capture;
        Metrics exp = zero_metrics(30);

        CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
        CHECK_STATUS(store.add("b", Tier::Warm, b.data(), b.size()), Status::Ok);
        exp.warm_bytes = 24;
        exp.peak_ram_bytes = 24;

        state.trigger_at = state.calls + 1;
        state.fault_after = 3;
        CHECK_STATUS(store.add("c", Tier::Warm, c.data(), c.size()), Status::Ok);
        exp.warm_bytes = 22;
        exp.evictions = 1;
        exp.eviction_drops = 1;
        exp.spill_failures = 1;
        EXPECT_METRICS(store, exp, "pressure spill failure drops a, add c succeeds");
        CHECK(!store.contains("a"));
        CHECK(store.tier_of("b") == Tier::Warm);
        CHECK(store.tier_of("c") == Tier::Warm);
        CHECK(list_dir(spill).empty());

        state.trigger_at = -1;
        CHECK_STATUS(read_key(store, "b", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, b, "b intact");
        CHECK_STATUS(read_key(store, "c", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, c, "c intact");
        CHECK_STATUS(store.add("d", Tier::Cold, d.data(), d.size()), Status::Ok);
        CHECK_STATUS(store.demote("b"), Status::Ok);
        CHECK_EQ_U64(list_dir(spill).size(), 2);
        CHECK_STATUS(read_key(store, "d", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, d, "d readback after recovery");
        CHECK_STATUS(read_key(store, "b", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, b, "b readback after recovery");
        exp.hits = 4;
        exp.promotions = 2;
        exp.readbacks = 2;
        exp.demotions = 1;
        exp.spills = 2;
        exp.warm_bytes = 28;
        exp.cold_bytes = 0;
        exp.peak_ram_bytes = 28;
        exp.peak_cold_bytes = 18;
        EXPECT_METRICS(store, exp, "recovered after pressure spill fault");
        CHECK(list_dir(spill).empty());
    }
}

// ---------------------------------------------------------------------------
// 7. Cold read-back failures (corrupt, missing, truncated) drop only the
//    broken entry; budget-blocked loads leave the cold entry untouched.
// ---------------------------------------------------------------------------
void test_readback_failures_and_budget_blocked_loads(const fs::path& root) {
    const fs::path spill = root / "t7-spill";
    fs::create_directories(spill);
    {
        BufferStore store(64, spill);
        const std::vector<std::uint8_t> a = make_pattern(16, 0x81);
        const std::vector<std::uint8_t> b = make_pattern(24, 0x82);
        const std::vector<std::uint8_t> c = make_pattern(12, 0x83);
        const std::vector<std::uint8_t> d = make_pattern(20, 0x84);
        const std::vector<std::uint8_t> w = make_pattern(12, 0x85);
        Capture capture;
        Metrics exp = zero_metrics(64);

        std::set<fs::path> before = list_dir(spill);
        CHECK_STATUS(store.add("a", Tier::Cold, a.data(), a.size()), Status::Ok);
        fs::path path_a;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_a);
        before = list_dir(spill);
        CHECK_STATUS(store.add("b", Tier::Cold, b.data(), b.size()), Status::Ok);
        fs::path path_b;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_b);
        CHECK_STATUS(store.add("w", Tier::Warm, w.data(), w.size()), Status::Ok);
        exp.cold_bytes = 40;
        exp.peak_cold_bytes = 40;
        exp.warm_bytes = 12;
        exp.peak_ram_bytes = 12;
        exp.spills = 2;
        EXPECT_METRICS(store, exp, "cold a,b and warm w");

        // 7a: corrupt one byte in place -> checksum mismatch -> entry dropped.
        CHECK(flip_byte(path_a, 5));
        CHECK(fs::file_size(path_a) == a.size());
        CHECK_STATUS(read_key(store, "a", capture), Status::IoError);
        CHECK_EQ_U64(capture.calls, 0);
        exp.readback_failures = 1;
        exp.cold_bytes = 24;
        EXPECT_METRICS(store, exp, "corrupt cold entry dropped");
        CHECK(!store.contains("a"));
        CHECK(!fs::exists(path_a));
        CHECK(fs::exists(path_b));
        CHECK(!fs::exists(path_a));  // broken file was cleaned up

        CHECK_STATUS(read_key(store, "b", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, b, "b readable after a was corrupt");
        exp.hits = 1;
        exp.promotions = 1;
        exp.readbacks = 1;
        exp.warm_bytes = 36;
        exp.peak_ram_bytes = 36;
        exp.cold_bytes = 0;
        EXPECT_METRICS(store, exp, "b loads correctly");
        CHECK(list_dir(spill).empty());

        before = list_dir(spill);
        CHECK_STATUS(store.add("c", Tier::Cold, c.data(), c.size()), Status::Ok);
        fs::path path_c;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_c);
        before = list_dir(spill);
        CHECK_STATUS(store.add("d", Tier::Cold, d.data(), d.size()), Status::Ok);
        fs::path path_d;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_d);
        exp.cold_bytes = 32;
        exp.spills = 4;
        EXPECT_METRICS(store, exp, "c and d added cold");

        // 7b: missing spill file -> IoError, broken entry dropped, no cleanup
        // failure because nothing was left to delete.
        std::error_code ec;
        CHECK(fs::remove(path_c, ec));
        CHECK(!ec);
        CHECK_STATUS(read_key(store, "c", capture), Status::IoError);
        CHECK_EQ_U64(capture.calls, 0);
        exp.readback_failures = 2;
        exp.cold_bytes = 20;
        EXPECT_METRICS(store, exp, "missing cold file dropped");
        CHECK(!store.contains("c"));
        CHECK(fs::exists(path_d));

        // 7c: truncated spill file -> IoError, broken entry and file removed.
        fs::resize_file(path_d, 7, ec);
        CHECK(!ec);
        CHECK_STATUS(read_key(store, "d", capture), Status::IoError);
        CHECK_EQ_U64(capture.calls, 0);
        exp.readback_failures = 3;
        exp.cold_bytes = 0;
        EXPECT_METRICS(store, exp, "truncated cold file dropped");
        CHECK(!store.contains("d"));
        CHECK(!fs::exists(path_d));
        CHECK(list_dir(spill).empty());
        CHECK_EQ_U64(exp.cleanup_failures, 0);
    }

    // 7d: hot pinning leaves too little RAM for a cold load: explicit error,
    // cold entry untouched; after release(), the load evicts warm data.
    const fs::path spill2 = root / "t7-spill2";
    fs::create_directories(spill2);
    {
        BufferStore store(40, spill2);
        const std::vector<std::uint8_t> cold = make_pattern(24, 0x91);
        const std::vector<std::uint8_t> pin = make_pattern(30, 0x92);
        const std::vector<std::uint8_t> cold2 = make_pattern(9, 0x93);
        Capture capture;
        std::set<fs::path> before = list_dir(spill2);
        CHECK_STATUS(store.add("cold", Tier::Cold, cold.data(), cold.size()),
                     Status::Ok);
        fs::path cold_path;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill2), cold_path);
        CHECK_STATUS(store.add("pin", Tier::Hot, pin.data(), pin.size()),
                     Status::Ok);
        Metrics exp = zero_metrics(40);
        exp.cold_bytes = 24;
        exp.peak_cold_bytes = 24;
        exp.hot_bytes = 30;
        exp.peak_ram_bytes = 30;
        exp.spills = 1;
        EXPECT_METRICS(store, exp, "cold + pinned hot");

        CHECK_STATUS(read_key(store, "cold", capture), Status::BudgetExhausted);
        CHECK_EQ_U64(capture.calls, 0);
        EXPECT_METRICS(store, exp, "blocked cold get changes nothing");
        CHECK(store.tier_of("cold") == Tier::Cold);
        CHECK(fs::exists(cold_path));
        CHECK_STATUS(store.promote("cold", Tier::Warm), Status::BudgetExhausted);
        EXPECT_METRICS(store, exp, "blocked promote changes nothing");

        CHECK_STATUS(store.release("pin"), Status::Ok);
        CHECK_STATUS(read_key(store, "cold", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, cold, "cold loaded after release");
        exp.hits = 1;
        exp.promotions = 1;
        exp.readbacks = 1;
        exp.evictions = 1;
        exp.demotions = 1;
        exp.spills = 2;
        exp.hot_bytes = 0;
        exp.warm_bytes = 24;
        exp.cold_bytes = 30;  // pin was evicted to cold to make room
        exp.peak_cold_bytes = 30;
        EXPECT_METRICS(store, exp, "cold loaded by spilling released warm pin");
        CHECK(store.tier_of("pin") == Tier::Cold);
        CHECK(store.tier_of("cold") == Tier::Warm);

        before = list_dir(spill2);
        CHECK_STATUS(store.add("cold2", Tier::Cold, cold2.data(), cold2.size()),
                     Status::Ok);
        fs::path cold2_path;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill2), cold2_path);
        exp.cold_bytes = 39;
        exp.peak_cold_bytes = 39;
        exp.spills = 3;
        CHECK_STATUS(store.promote("cold2", Tier::Hot), Status::Ok);
        exp.promotions = 2;
        exp.readbacks = 2;
        exp.hot_bytes = 9;
        exp.cold_bytes = 30;
        exp.peak_ram_bytes = 33;
        EXPECT_METRICS(store, exp, "promote to hot");
        CHECK(store.tier_of("cold2") == Tier::Hot);
        CHECK(!fs::exists(cold2_path));
        CHECK_STATUS(read_key(store, "cold2", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, cold2, "promoted hot content");
        exp.hits = 2;
        CHECK_STATUS(store.release("cold2"), Status::Ok);
        CHECK(store.tier_of("cold2") == Tier::Warm);
        exp.hot_bytes = 0;
        exp.warm_bytes = 33;
        EXPECT_METRICS(store, exp, "promoted entry released");
        CHECK_EQ_U64(list_dir(spill2).size(), 1);
    }
}

// ---------------------------------------------------------------------------
// 8. remove()/clear(): cancel releases RAM immediately; close clears memory,
//    files and current accounting; deletion failures are reported and recoverable.
// ---------------------------------------------------------------------------
void test_remove_clear_and_cleanup_failures(const fs::path& root) {
    const fs::path spill = root / "t8-spill";
    fs::create_directories(spill);
    const std::vector<std::uint8_t> h = make_pattern(10, 0x31);
    const std::vector<std::uint8_t> w = make_pattern(20, 0x32);
    const std::vector<std::uint8_t> c = make_pattern(30, 0x33);
    const std::vector<std::uint8_t> w2 = make_pattern(15, 0x34);
    const std::vector<std::uint8_t> fresh = make_pattern(8, 0x35);
    {
        BufferStore store(100, spill);
        CHECK_STATUS(store.add("h", Tier::Hot, h.data(), h.size()), Status::Ok);
        CHECK_STATUS(store.add("w", Tier::Warm, w.data(), w.size()), Status::Ok);
        CHECK_STATUS(store.add("c", Tier::Cold, c.data(), c.size()), Status::Ok);
        CHECK_STATUS(store.add("w2", Tier::Warm, w2.data(), w2.size()),
                     Status::Ok);
        CHECK_STATUS(store.demote("w2"), Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.hot_bytes = 10;
        exp.warm_bytes = 20;
        exp.cold_bytes = 45;
        exp.peak_ram_bytes = 45;
        exp.peak_cold_bytes = 45;
        exp.spills = 2;
        exp.demotions = 1;
        EXPECT_METRICS(store, exp, "before remove/clear");
        CHECK_EQ_U64(list_dir(spill).size(), 2);

        // Cancel in-flight hot use: remove() frees the pinned bytes immediately.
        CHECK_STATUS(store.remove("h"), Status::Ok);
        CHECK(!store.contains("h"));
        exp.hot_bytes = 0;
        exp.warm_bytes = 20;
        EXPECT_METRICS(store, exp, "remove hot frees immediately");
        Capture capture;
        CHECK_STATUS(read_key(store, "h", capture), Status::NotFound);
        CHECK_EQ_U64(capture.calls, 0);
        exp.misses = 1;

        CHECK_STATUS(store.remove("w"), Status::Ok);
        CHECK_STATUS(store.remove("c"), Status::Ok);
        exp.warm_bytes = 0;
        exp.cold_bytes = 15;
        EXPECT_METRICS(store, exp, "remove warm and cold");
        CHECK_EQ_U64(list_dir(spill).size(), 1);
        CHECK_STATUS(store.remove("missing"), Status::NotFound);
        CHECK_STATUS(store.remove("bad key"), Status::InvalidKey);
        EXPECT_METRICS(store, exp, "remove of missing/invalid key");

        // Session close: everything owned is cleared.
        std::vector<fs::path> undeleted = {fs::path("stale")};
        CHECK_STATUS(store.clear(&undeleted), Status::Ok);
        CHECK(undeleted.empty());
        exp.warm_bytes = 0;
        exp.cold_bytes = 0;
        EXPECT_METRICS(store, exp, "clear zeroes current accounting");
        CHECK(list_dir(spill).empty());
        CHECK(!store.contains("c"));
        CHECK(!store.tier_of("w2").has_value());
        CHECK_STATUS(store.clear(nullptr), Status::Ok);
        CHECK_STATUS(store.clear(&undeleted), Status::Ok);

        // The store is reusable after clear; peaks keep their historical max.
        CHECK_STATUS(store.add("fresh", Tier::Warm, fresh.data(), fresh.size()),
                     Status::Ok);
        exp.warm_bytes = 8;
        CHECK_STATUS(read_key(store, "fresh", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, fresh, "store reusable after clear");
        exp.hits = 1;
        EXPECT_METRICS(store, exp, "reuse after clear");
        CHECK_STATUS(store.clear(nullptr), Status::Ok);
        exp.warm_bytes = 0;
        EXPECT_METRICS(store, exp, "second clear");
    }
    CHECK(list_dir(spill).empty());

    // Destructor removes owned spill files best-effort.
    {
        BufferStore scoped(100, spill);
        const std::vector<std::uint8_t> x = make_pattern(5, 0x36);
        const std::vector<std::uint8_t> y = make_pattern(6, 0x37);
        CHECK_STATUS(scoped.add("x", Tier::Cold, x.data(), x.size()), Status::Ok);
        CHECK_STATUS(scoped.add("y", Tier::Warm, y.data(), y.size()), Status::Ok);
        CHECK_STATUS(scoped.demote("y"), Status::Ok);
        CHECK_EQ_U64(list_dir(spill).size(), 2);
    }
    CHECK(list_dir(spill).empty());

    {
        BufferStore empty_store(8, spill);
        std::vector<fs::path> undeleted;
        CHECK_STATUS(empty_store.clear(&undeleted), Status::Ok);
        CHECK(undeleted.empty());
        EXPECT_METRICS(empty_store, zero_metrics(8), "clear on empty store");
    }

    // 8b: blocked deletion -> CleanupFailed, entry/file stay accounted,
    // undeleted path reported, retry after unblocking succeeds.
    {
        BufferStore store(64, spill);
        const std::vector<std::uint8_t> hh = make_pattern(8, 0x41);
        const std::vector<std::uint8_t> ww = make_pattern(8, 0x42);
        const std::vector<std::uint8_t> cc = make_pattern(16, 0x43);
        const std::vector<std::uint8_t> ww2 = make_pattern(16, 0x44);
        CHECK_STATUS(store.add("h", Tier::Hot, hh.data(), hh.size()), Status::Ok);
        CHECK_STATUS(store.add("w", Tier::Warm, ww.data(), ww.size()), Status::Ok);
        std::set<fs::path> before = list_dir(spill);
        CHECK_STATUS(store.add("c", Tier::Cold, cc.data(), cc.size()), Status::Ok);
        fs::path path_c;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_c);
        CHECK_STATUS(store.add("w2", Tier::Warm, ww2.data(), ww2.size()),
                     Status::Ok);
        before = list_dir(spill);
        CHECK_STATUS(store.demote("w2"), Status::Ok);
        fs::path path_w2;
        EXPECT_ONE_NEW_FILE(before, list_dir(spill), path_w2);
        Metrics exp = zero_metrics(64);
        exp.hot_bytes = 8;
        exp.warm_bytes = 8;
        exp.cold_bytes = 32;
        exp.peak_ram_bytes = 32;
        exp.peak_cold_bytes = 32;
        exp.spills = 2;
        exp.demotions = 1;
        EXPECT_METRICS(store, exp, "8b fixture");

        // Replace c's spill file with a non-empty directory: portable way to
        // make the store's file deletion fail deterministically.
        std::error_code ec;
        CHECK(fs::remove(path_c, ec));
        CHECK(!ec);
        CHECK(fs::create_directory(path_c, ec));
        CHECK(!ec);
        const std::vector<std::uint8_t> blocker = {'x', 'y', 'z'};
        CHECK(write_file(path_c / "blocker.bin", blocker));
        {
            std::error_code probe_ec;
            (void)fs::remove(path_c, probe_ec);
            CHECK(static_cast<bool>(probe_ec));  // obstacle really blocks remove
        }

        std::vector<fs::path> undeleted;
        CHECK_STATUS(store.clear(&undeleted), Status::CleanupFailed);
        CHECK_EQ_U64(undeleted.size(), 1);
        if (undeleted.size() == 1) {
            CHECK(undeleted[0] == path_c);
        }
        exp.hot_bytes = 0;
        exp.warm_bytes = 0;
        exp.cold_bytes = 16;  // only c remains accounted
        exp.cleanup_failures = 1;
        EXPECT_METRICS(store, exp, "clear reports undeleted cold file");
        CHECK(store.tier_of("c") == Tier::Cold);
        CHECK(store.contains("c"));
        CHECK(!store.contains("h"));
        CHECK(!store.contains("w"));
        CHECK(!store.contains("w2"));
        CHECK(!fs::exists(path_w2));
        CHECK(fs::exists(path_c));

        CHECK_STATUS(store.remove("c"), Status::CleanupFailed);
        exp.cleanup_failures = 2;
        EXPECT_METRICS(store, exp, "remove reports undeleted cold file");
        CHECK(store.tier_of("c") == Tier::Cold);

        CHECK_STATUS(store.clear(&undeleted), Status::CleanupFailed);
        CHECK_EQ_U64(undeleted.size(), 1);
        if (undeleted.size() == 1) {
            CHECK(undeleted[0] == path_c);
        }
        exp.cleanup_failures = 3;
        EXPECT_METRICS(store, exp, "repeated clear still reports and preserves");

        CHECK(fs::remove_all(path_c, ec) >= 1);
        CHECK(!ec);
        CHECK(!fs::exists(path_c));
        CHECK_STATUS(store.clear(&undeleted), Status::Ok);
        CHECK(undeleted.empty());
        exp.cold_bytes = 0;
        EXPECT_METRICS(store, exp, "clear succeeds after unblocking");
        CHECK(!store.contains("c"));
        CHECK(!store.tier_of("c").has_value());
        CHECK(list_dir(spill).empty());
    }
}

// ---------------------------------------------------------------------------
// 9. Arithmetic overflow guards, zero budget, oversize rejection and the
//    allocation-failure path.
// ---------------------------------------------------------------------------
void test_overflow_zero_budget_and_allocation_failure(const fs::path& root) {
    const fs::path spill = root / "t9-spill";
    fs::create_directories(spill);
    const std::uint8_t byte = 0x42;

    {
        BufferStore zero(0, spill);
        CHECK_STATUS(zero.add("a", Tier::Warm, &byte, 1), Status::BudgetExhausted);
        CHECK_STATUS(zero.add("a", Tier::Hot, &byte, 1), Status::BudgetExhausted);
        CHECK_STATUS(zero.add("a", Tier::Cold, &byte, 1), Status::BudgetExhausted);
        EXPECT_METRICS(zero, zero_metrics(0), "zero budget rejects everything");
        CHECK(!zero.contains("a"));
        CHECK(list_dir(spill).empty());
        CHECK_STATUS(zero.clear(nullptr), Status::Ok);
    }

    if (std::numeric_limits<std::size_t>::max() ==
        std::numeric_limits<std::uint64_t>::max()) {
        // With a UINT64_MAX budget, naively computing ram_used + size for
        // size == SIZE_MAX would wrap to 0 and look affordable. The store must
        // reject it as BudgetExhausted (only 0 bytes are free after 1 pinned
        // byte, and size - free overflows nothing thanks to subtraction-based
        // arithmetic) BEFORE attempting any allocation.
        BufferStore store(std::numeric_limits<std::uint64_t>::max(), spill);
        const std::uint8_t anchor = 0x5A;
        CHECK_STATUS(store.add("pin", Tier::Hot, &anchor, 1), Status::Ok);
        Metrics exp = zero_metrics(std::numeric_limits<std::uint64_t>::max());
        exp.hot_bytes = 1;
        exp.peak_ram_bytes = 1;
        const std::uint8_t dummy = 0;
        CHECK_STATUS(store.add("wrap", Tier::Warm, &dummy,
                               std::numeric_limits<std::size_t>::max()),
                     Status::BudgetExhausted);
        EXPECT_METRICS(store, exp, "ram_used + size overflow rejected");
        CHECK(!store.contains("wrap"));

        // size == budget - ram_used is arithmetically feasible, but a single
        // object above PTRDIFF_MAX is not representable: reject deterministically
        // before allocation and leave the existing hot entry untouched.
        CHECK_STATUS(store.add("toobig", Tier::Warm, &dummy,
                               std::numeric_limits<std::size_t>::max() - 1),
                     Status::AllocationFailed);
        EXPECT_METRICS(store, exp, "impossible allocation fails cleanly");
        CHECK(!store.contains("toobig"));
        CHECK_STATUS(store.remove("pin"), Status::Ok);
        CHECK(list_dir(spill).empty());
    }

    {
        BufferStore store(100, spill);
        const std::vector<std::uint8_t> a = make_pattern(40, 0xA9);
        const std::vector<std::uint8_t> big = make_pattern(100, 0xAA);
        const std::vector<std::uint8_t> over(101, 0xAB);
        const std::uint8_t dummy = 0;
        CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.warm_bytes = 40;
        exp.peak_ram_bytes = 40;

        CHECK_STATUS(store.add("huge", Tier::Warm, &dummy,
                               std::numeric_limits<std::size_t>::max() - 10),
                     Status::BudgetExhausted);
        CHECK_STATUS(store.add("over", Tier::Warm, over.data(), over.size()),
                     Status::BudgetExhausted);
        CHECK_STATUS(store.add("cold-over", Tier::Cold, over.data(), over.size()),
                     Status::BudgetExhausted);
        EXPECT_METRICS(store, exp, "oversize rejected without wrapping or writing");
        CHECK(list_dir(spill).empty());
        CHECK(!store.contains("huge"));
        CHECK(!store.contains("over"));
        CHECK(!store.contains("cold-over"));

        // size == budget is allowed; it evicts the existing 40-byte warm row.
        CHECK_STATUS(store.add("big", Tier::Warm, big.data(), big.size()),
                     Status::Ok);
        exp.warm_bytes = 100;
        exp.cold_bytes = 40;
        exp.peak_ram_bytes = 100;
        exp.peak_cold_bytes = 40;
        exp.evictions = 1;
        exp.demotions = 1;
        exp.spills = 1;
        EXPECT_METRICS(store, exp, "size equal to budget fits after eviction");
        CHECK(store.tier_of("a") == Tier::Cold);
        CHECK(list_dir(spill).size() == 1);
        Capture capture;
        CHECK_STATUS(read_key(store, "big", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, big, "full-budget entry intact");
        CHECK_STATUS(store.clear(nullptr), Status::Ok);
        CHECK(list_dir(spill).empty());
    }

    {
        const fs::path spill2 = root / "t9-spill2";
        fs::create_directories(spill2);
        BufferStore store(100, spill2);
        const std::vector<std::uint8_t> p = make_pattern(50, 0xB1);
        const std::vector<std::uint8_t> q = make_pattern(50, 0xB2);
        const std::vector<std::uint8_t> r = make_pattern(60, 0xB3);
        CHECK_STATUS(store.add("P", Tier::Hot, p.data(), p.size()), Status::Ok);
        CHECK_STATUS(store.add("Q", Tier::Warm, q.data(), q.size()), Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.hot_bytes = 50;
        exp.warm_bytes = 50;
        exp.peak_ram_bytes = 100;
        // Only 50 warm bytes are evictable; the incoming 60-byte entry needs
        // 60, so the request is infeasible and must not evict Q as a side effect.
        CHECK_STATUS(store.add("R", Tier::Warm, r.data(), r.size()),
                     Status::BudgetExhausted);
        EXPECT_METRICS(store, exp, "pinned + warm cannot fit 60-byte entry");
        CHECK(store.tier_of("Q") == Tier::Warm);
        CHECK(list_dir(spill2).empty());
        Capture capture;
        CHECK_STATUS(read_key(store, "Q", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, q, "Q untouched by rejected add");
        exp.hits = 1;
        EXPECT_METRICS(store, exp, "hit counted after rejected add");
        CHECK_STATUS(store.clear(nullptr), Status::Ok);
    }
}

std::string metrics_fingerprint(const Metrics& m) {
    char buffer[640] = {};
    std::snprintf(
        buffer, sizeof(buffer),
        "budget=%llu hot=%llu warm=%llu cold=%llu peak_ram=%llu peak_cold=%llu "
        "hits=%llu misses=%llu promotions=%llu demotions=%llu evictions=%llu "
        "drops=%llu spills=%llu spill_failures=%llu readbacks=%llu "
        "readback_failures=%llu cleanup_failures=%llu",
        static_cast<unsigned long long>(m.ram_budget_bytes),
        static_cast<unsigned long long>(m.hot_bytes),
        static_cast<unsigned long long>(m.warm_bytes),
        static_cast<unsigned long long>(m.cold_bytes),
        static_cast<unsigned long long>(m.peak_ram_bytes),
        static_cast<unsigned long long>(m.peak_cold_bytes),
        static_cast<unsigned long long>(m.hits),
        static_cast<unsigned long long>(m.misses),
        static_cast<unsigned long long>(m.promotions),
        static_cast<unsigned long long>(m.demotions),
        static_cast<unsigned long long>(m.evictions),
        static_cast<unsigned long long>(m.eviction_drops),
        static_cast<unsigned long long>(m.spills),
        static_cast<unsigned long long>(m.spill_failures),
        static_cast<unsigned long long>(m.readbacks),
        static_cast<unsigned long long>(m.readback_failures),
        static_cast<unsigned long long>(m.cleanup_failures));
    return std::string(buffer);
}

std::string hex_bytes(const std::vector<std::uint8_t>& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t byte : bytes) {
        out.push_back(digits[(byte >> 4) & 0x0F]);
        out.push_back(digits[byte & 0x0F]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 10. Determinism: two independent stores running the same script produce
//     identical metrics, tiers, data and spill files.
// ---------------------------------------------------------------------------
struct DeterminismSnapshot {
    Metrics metrics_after_script{};
    std::string fingerprint;
};

DeterminismSnapshot run_determinism_script(const fs::path& spill) {
    fs::create_directories(spill);
    BufferStore store(48, spill);
    const std::vector<std::vector<std::uint8_t>> data = {
        make_pattern(14, 0xC0), make_pattern(18, 0xC1), make_pattern(10, 0xC2),
        make_pattern(20, 0xC3), make_pattern(16, 0xC4), make_pattern(24, 0xC5),
        make_pattern(10, 0xC6),
    };
    const std::vector<std::string> keys = {"k0", "k1", "k2", "k3", "k4", "k5",
                                           "k6"};
    Capture capture;
    CHECK_STATUS(store.add(keys[0], Tier::Warm, data[0].data(), data[0].size()),
                 Status::Ok);
    CHECK_STATUS(store.add(keys[1], Tier::Warm, data[1].data(), data[1].size()),
                 Status::Ok);
    CHECK_STATUS(store.add(keys[2], Tier::Warm, data[2].data(), data[2].size()),
                 Status::Ok);
    CHECK_STATUS(read_key(store, keys[1], capture), Status::Ok);
    CHECK_STATUS(store.add(keys[3], Tier::Warm, data[3].data(), data[3].size()),
                 Status::Ok);
    CHECK_STATUS(read_key(store, keys[0], capture), Status::Ok);
    CHECK_STATUS(store.add(keys[4], Tier::Cold, data[4].data(), data[4].size()),
                 Status::Ok);
    CHECK_STATUS(store.add(keys[5], Tier::Warm, data[5].data(), data[5].size()),
                 Status::Ok);
    CHECK_STATUS(store.add(keys[6], Tier::Hot, data[6].data(), data[6].size()),
                 Status::Ok);
    CHECK_STATUS(store.release(keys[6]), Status::Ok);
    CHECK_STATUS(read_key(store, keys[6], capture), Status::Ok);
    CHECK_STATUS(store.promote("missing", Tier::Warm), Status::NotFound);
    CHECK_STATUS(read_key(store, "missing", capture), Status::NotFound);
    CHECK_STATUS(store.remove(keys[1]), Status::Ok);
    CHECK_STATUS(store.demote(keys[5]), Status::Ok);
    CHECK_STATUS(store.promote(keys[2], Tier::Warm), Status::Ok);
    CHECK_STATUS(read_key(store, keys[4], capture), Status::Ok);

    DeterminismSnapshot snapshot;
    snapshot.metrics_after_script = store.metrics();
    CHECK(snapshot.metrics_after_script.hits >= 4);
    CHECK(snapshot.metrics_after_script.evictions >= 4);
    CHECK(snapshot.metrics_after_script.spills >= 5);
    CHECK(snapshot.metrics_after_script.promotions >= 2);
    CHECK(snapshot.metrics_after_script.cold_bytes > 0);
    CHECK(snapshot.metrics_after_script.warm_bytes +
              snapshot.metrics_after_script.hot_bytes <=
          48);

    std::string text = metrics_fingerprint(snapshot.metrics_after_script);
    text += "\n";
    for (std::size_t i = 0; i < keys.size(); ++i) {
        text += keys[i];
        text += " exists=";
        const std::optional<Tier> tier = store.tier_of(keys[i]);
        text += store.contains(keys[i]) ? "1" : "0";
        text += " tier=";
        if (tier.has_value()) {
            text += std::to_string(static_cast<unsigned>(*tier));
        } else {
            text += "-";
        }
        const Status status = read_key(store, keys[i], capture);
        text += " status=";
        text += status_name(status);
        text += " calls=";
        text += std::to_string(capture.calls);
        text += " bytes=";
        text += hex_bytes(capture.bytes);
        text += "\n";
    }
    const std::set<fs::path> entries = list_dir(spill);
    for (const fs::path& file : entries) {
        text += "file=";
        text += file.filename().string();
        text += " content=";
        text += hex_bytes(read_file(file));
        text += "\n";
    }
    text += metrics_fingerprint(store.metrics());
    snapshot.fingerprint = text;
    return snapshot;
}

void test_determinism(const fs::path& root) {
    const fs::path spill_a = root / "t10-spill-a";
    const fs::path spill_b = root / "t10-spill-b";
    const DeterminismSnapshot first = run_determinism_script(spill_a);
    const DeterminismSnapshot second = run_determinism_script(spill_b);
    CHECK(metrics_fingerprint(first.metrics_after_script) ==
          metrics_fingerprint(second.metrics_after_script));
    CHECK(first.fingerprint == second.fingerprint);
    CHECK(!first.fingerprint.empty());

    // The script's expected operation-boundary accounting (see core/README.md).
    Metrics exp = zero_metrics(48);
    exp.hot_bytes = 0;
    exp.warm_bytes = 36;
    exp.cold_bytes = 58;
    exp.peak_ram_bytes = 48;
    exp.peak_cold_bytes = 70;
    exp.hits = 4;
    exp.misses = 1;
    exp.promotions = 3;
    exp.demotions = 6;
    exp.evictions = 5;
    exp.eviction_drops = 0;
    exp.spills = 7;
    exp.spill_failures = 0;
    exp.readbacks = 3;
    exp.readback_failures = 0;
    exp.cleanup_failures = 0;
    expect_metrics_at(first.metrics_after_script, exp,
                      "deterministic script metrics", __FILE__, __LINE__);
}

// ---------------------------------------------------------------------------
// 11. Cancel/close semantics using remove()/clear(): cancelling an in-flight
//     hot buffer frees its bytes at once; closing a session clears RAM, spill
//     files and current accounting while keeping cumulative counters/peaks.
// ---------------------------------------------------------------------------
void test_cancel_and_close_semantics(const fs::path& root) {
    const fs::path spill = root / "t11-spill";
    fs::create_directories(spill);
    BufferStore store(64, spill);
    const std::vector<std::uint8_t> drag = make_pattern(16, 0xD1);
    const std::vector<std::uint8_t> cache_a = make_pattern(16, 0xD2);
    const std::vector<std::uint8_t> cache_b = make_pattern(16, 0xD3);
    const std::vector<std::uint8_t> snap = make_pattern(8, 0xD4);
    const std::vector<std::uint8_t> replacement = make_pattern(32, 0xD5);
    const std::vector<std::uint8_t> next = make_pattern(64, 0xD6);
    Capture capture;
    Metrics exp = zero_metrics(64);

    CHECK_STATUS(store.add("drag-preview", Tier::Hot, drag.data(), drag.size()),
                 Status::Ok);
    CHECK_STATUS(store.add("cache-a", Tier::Warm, cache_a.data(),
                           cache_a.size()),
                 Status::Ok);
    CHECK_STATUS(store.add("cache-b", Tier::Warm, cache_b.data(),
                           cache_b.size()),
                 Status::Ok);
    CHECK_STATUS(store.demote("cache-b"), Status::Ok);
    CHECK_STATUS(store.add("snapshot-2", Tier::Cold, snap.data(), snap.size()),
                 Status::Ok);
    exp.hot_bytes = 16;
    exp.warm_bytes = 16;
    exp.cold_bytes = 24;
    exp.peak_ram_bytes = 48;
    exp.peak_cold_bytes = 24;
    exp.demotions = 1;
    exp.spills = 2;
    EXPECT_METRICS(store, exp, "session before cancel");

    // Cancel: the in-use hot buffer is removed and its budget becomes free.
    CHECK_STATUS(store.remove("drag-preview"), Status::Ok);
    CHECK(!store.contains("drag-preview"));
    CHECK(!store.tier_of("drag-preview").has_value());
    exp.hot_bytes = 0;
    exp.warm_bytes = 16;
    EXPECT_METRICS(store, exp, "cancel frees hot bytes immediately");

    CHECK_STATUS(store.add("replacement", Tier::Warm, replacement.data(),
                           replacement.size()),
                 Status::Ok);
    exp.warm_bytes = 48;
    EXPECT_METRICS(store, exp, "replacement fits without eviction");
    CHECK(!store.contains("drag-preview"));
    CHECK_EQ_U64(exp.evictions, 0);
    CHECK_EQ_U64(exp.eviction_drops, 0);

    CHECK_STATUS(read_key(store, "cache-a", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, cache_a, "cache-a preserved across cancel");
    CHECK_STATUS(read_key(store, "snapshot-2", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, snap, "cold snapshot readback");
    CHECK_STATUS(store.remove("snapshot-2"), Status::Ok);  // keep file set small
    exp.hits = 2;
    exp.promotions = 1;
    exp.readbacks = 1;
    exp.warm_bytes = 56;  // before removing snapshot-2 (8 bytes) again
    exp.peak_ram_bytes = 56;
    // After removing snapshot-2, warm is back to 48; cold still holds cache-b.
    exp.warm_bytes = 48;
    exp.cold_bytes = 16;
    EXPECT_METRICS(store, exp, "session state before close");

    // Close: memory, files and current accounting all go to zero.
    std::vector<fs::path> undeleted;
    CHECK_STATUS(store.clear(&undeleted), Status::Ok);
    CHECK(undeleted.empty());
    exp.warm_bytes = 0;
    exp.cold_bytes = 0;
    EXPECT_METRICS(store, exp, "close clears memory, files and accounting");
    CHECK(list_dir(spill).empty());
    CHECK(!store.contains("cache-a"));
    CHECK(!store.contains("cache-b"));
    CHECK(!store.contains("replacement"));
    CHECK(!store.contains("snapshot-2"));
    CHECK_STATUS(read_key(store, "cache-a", capture), Status::NotFound);
    exp.misses = 1;
    EXPECT_METRICS(store, exp, "closed session has no entries");

    // The store object can serve a fresh session after clear().
    CHECK_STATUS(store.add("next-session", Tier::Warm, next.data(), next.size()),
                 Status::Ok);
    exp.warm_bytes = 64;
    exp.peak_ram_bytes = 64;
    CHECK_STATUS(read_key(store, "next-session", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, next, "next session data");
    exp.hits = 3;
    EXPECT_METRICS(store, exp, "fresh session after close");
    CHECK_STATUS(store.clear(nullptr), Status::Ok);
    exp.warm_bytes = 0;
    EXPECT_METRICS(store, exp, "final close");
    CHECK(list_dir(spill).empty());
}

// ---------------------------------------------------------------------------
// 12. High/low watermark hysteresis, pinned hot entries and spill failure.
// ---------------------------------------------------------------------------
void test_watermark_hysteresis(const fs::path& root) {
    const fs::path spill = root / "t12-watermarks-a";
    fs::create_directories(spill);
    BufferStore store(100, spill);
    const std::vector<std::uint8_t> a = make_pattern(40, 0xA1);
    const std::vector<std::uint8_t> b = make_pattern(30, 0xB2);
    const std::vector<std::uint8_t> c = make_pattern(20, 0xC3);
    const std::vector<std::uint8_t> d = make_pattern(20, 0xD4);
    Capture capture;
    Metrics exp = zero_metrics(100);

    CHECK_EQ_U64(store.high_watermark_bytes(), 100);
    CHECK_EQ_U64(store.low_watermark_bytes(), 100);
    CHECK_STATUS(store.set_watermarks(101, 50), Status::InvalidArgument);
    CHECK_EQ_U64(store.high_watermark_bytes(), 100);
    CHECK_EQ_U64(store.low_watermark_bytes(), 100);
    CHECK_STATUS(store.set_watermarks(50, 51), Status::InvalidArgument);
    CHECK_EQ_U64(store.high_watermark_bytes(), 100);
    CHECK_EQ_U64(store.low_watermark_bytes(), 100);
    CHECK_STATUS(store.set_watermarks(60, 30), Status::Ok);
    CHECK_EQ_U64(store.high_watermark_bytes(), 60);
    CHECK_EQ_U64(store.low_watermark_bytes(), 30);
    EXPECT_METRICS(store, exp, "set watermarks on empty store");

    CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
    exp.warm_bytes = 40;
    exp.peak_ram_bytes = 40;
    EXPECT_METRICS(store, exp, "below high watermark no eviction");

    // 40 + 30 crosses high=60; eviction continues below high until low=30.
    CHECK_STATUS(store.add("b", Tier::Warm, b.data(), b.size()), Status::Ok);
    exp.warm_bytes = 30;
    exp.cold_bytes = 40;
    exp.peak_cold_bytes = 40;
    exp.evictions = 1;
    exp.demotions = 1;
    exp.spills = 1;
    EXPECT_METRICS(store, exp, "crossing high evicts to low");
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("b") == Tier::Warm);

    // 30 + 20 = 50: above low but below high, so hysteresis keeps it warm.
    CHECK_STATUS(store.add("c", Tier::Warm, c.data(), c.size()), Status::Ok);
    exp.warm_bytes = 50;
    exp.peak_ram_bytes = 50;
    EXPECT_METRICS(store, exp, "between watermarks keeps warm");
    CHECK(store.tier_of("b") == Tier::Warm);
    CHECK(store.tier_of("c") == Tier::Warm);

    // 50 + 20 crosses high again; b(30) then c(20) leave only d(20) <= low30.
    CHECK_STATUS(store.add("d", Tier::Warm, d.data(), d.size()), Status::Ok);
    exp.warm_bytes = 20;
    exp.cold_bytes = 90;
    exp.peak_cold_bytes = 90;
    exp.evictions = 3;
    exp.demotions = 3;
    exp.spills = 3;
    EXPECT_METRICS(store, exp, "new protected entry and LRU order");
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("b") == Tier::Cold);
    CHECK(store.tier_of("c") == Tier::Cold);
    CHECK(store.tier_of("d") == Tier::Warm);

    // Cold read-back loads a(40): 20 + 40 = 60 does not exceed high.
    CHECK_STATUS(read_key(store, "a", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, a, "watermark cold readback data");
    CHECK(store.tier_of("a") == Tier::Warm);
    CHECK(store.tier_of("d") == Tier::Warm);
    exp.warm_bytes = 60;
    exp.peak_ram_bytes = 60;
    exp.cold_bytes = 50;
    exp.hits = 1;
    exp.promotions = 1;
    exp.readbacks = 1;
    EXPECT_METRICS(store, exp, "cold readback within high watermark");

    // Loading b(30) makes 90 > high; evict LRU d(20) then a(40) -> b(30).
    CHECK_STATUS(read_key(store, "b", capture), Status::Ok);
    EXPECT_BYTES(capture.bytes, b, "watermark second readback data");
    CHECK(store.tier_of("b") == Tier::Warm);
    CHECK(store.tier_of("a") == Tier::Cold);
    CHECK(store.tier_of("d") == Tier::Cold);
    exp.hits = 2;
    exp.promotions = 2;
    exp.readbacks = 2;
    exp.evictions = 5;
    exp.demotions = 5;
    exp.spills = 5;
    exp.warm_bytes = 30;
    exp.cold_bytes = 80;
    EXPECT_METRICS(store, exp, "promotion crossing high evicts to low");
}

void test_watermark_pinning_and_failures(const fs::path& root) {
    const fs::path pinned_spill = root / "t12-watermarks-pinned";
    fs::create_directories(pinned_spill);
    {
        BufferStore store(100, pinned_spill);
        CHECK_STATUS(store.set_watermarks(60, 30), Status::Ok);
        const std::vector<std::uint8_t> hot = make_pattern(60, 0x11);
        const std::vector<std::uint8_t> warm = make_pattern(20, 0x22);
        Metrics exp = zero_metrics(100);
        CHECK_STATUS(store.add("hot", Tier::Hot, hot.data(), hot.size()),
                     Status::Ok);
        exp.hot_bytes = 60;
        exp.peak_ram_bytes = 60;
        CHECK_STATUS(store.add("warm", Tier::Warm, warm.data(), warm.size()),
                     Status::Ok);
        // New warm is protected in add(); hot is pinned; no victim, usage 80.
        exp.warm_bytes = 20;
        exp.peak_ram_bytes = 80;
        EXPECT_METRICS(store, exp, "pinned hot keeps usage above high");
        CHECK(store.tier_of("hot") == Tier::Hot);
        CHECK(store.tier_of("warm") == Tier::Warm);

        CHECK_STATUS(store.release("hot"), Status::Ok);
        // release makes hot evictable; LRU warm(20) then released hot(60).
        exp.hot_bytes = 0;
        exp.warm_bytes = 0;
        exp.cold_bytes = 80;
        exp.peak_cold_bytes = 80;
        exp.evictions = 2;
        exp.demotions = 2;
        exp.spills = 2;
        EXPECT_METRICS(store, exp, "release enforces watermark to low");
        CHECK(store.tier_of("hot") == Tier::Cold);
        CHECK(store.tier_of("warm") == Tier::Cold);
    }
    {
        const fs::path self_spill = root / "t12-watermarks-self";
        fs::create_directories(self_spill);
        BufferStore store(100, self_spill);
        CHECK_STATUS(store.set_watermarks(60, 30), Status::Ok);
        const std::vector<std::uint8_t> hot = make_pattern(80, 0x33);
        CHECK_STATUS(store.add("hot", Tier::Hot, hot.data(), hot.size()),
                     Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.hot_bytes = 80;
        exp.peak_ram_bytes = 80;
        CHECK_STATUS(store.release("hot"), Status::Ok);
        exp.hot_bytes = 0;
        exp.cold_bytes = 80;
        exp.peak_cold_bytes = 80;
        exp.evictions = 1;
        exp.demotions = 1;
        exp.spills = 1;
        EXPECT_METRICS(store, exp, "released entry itself spills under pressure");
        CHECK(store.tier_of("hot") == Tier::Cold);
    }
    {
        const fs::path setter_spill = root / "t12-watermarks-setter";
        fs::create_directories(setter_spill);
        BufferStore store(100, setter_spill);
        const std::vector<std::uint8_t> a = make_pattern(40, 0x44);
        const std::vector<std::uint8_t> b = make_pattern(40, 0x55);
        CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
        CHECK_STATUS(store.add("b", Tier::Warm, b.data(), b.size()), Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.warm_bytes = 80;
        exp.peak_ram_bytes = 80;
        EXPECT_METRICS(store, exp, "default watermarks only enforce budget");
        CHECK_STATUS(store.set_watermarks(50, 20), Status::Ok);
        exp.warm_bytes = 0;
        exp.cold_bytes = 80;
        exp.peak_cold_bytes = 80;
        exp.evictions = 2;
        exp.demotions = 2;
        exp.spills = 2;
        EXPECT_METRICS(store, exp, "lowering watermarks immediately evicts");
        CHECK(store.tier_of("a") == Tier::Cold);
        CHECK(store.tier_of("b") == Tier::Cold);
    }
    {
        const fs::path fault_spill = root / "t12-watermarks-fault";
        fs::create_directories(fault_spill);
        BufferStore store(100, fault_spill);
        CHECK_STATUS(store.set_watermarks(60, 30), Status::Ok);
        store.set_spill_fault_hook(
            [](const fs::path&, std::uint64_t) -> std::optional<std::uint64_t> {
                return std::uint64_t{0};
            });
        const std::vector<std::uint8_t> a = make_pattern(25, 0x66);
        const std::vector<std::uint8_t> b = make_pattern(25, 0x77);
        const std::vector<std::uint8_t> c = make_pattern(20, 0x88);
        CHECK_STATUS(store.add("a", Tier::Warm, a.data(), a.size()), Status::Ok);
        CHECK_STATUS(store.add("b", Tier::Warm, b.data(), b.size()), Status::Ok);
        CHECK_STATUS(store.add("c", Tier::Warm, c.data(), c.size()), Status::Ok);
        Metrics exp = zero_metrics(100);
        exp.warm_bytes = 20;
        exp.peak_ram_bytes = 50;
        exp.evictions = 2;
        exp.eviction_drops = 2;
        exp.spill_failures = 2;
        EXPECT_METRICS(store, exp, "failed spills drop warm victims under high");
        CHECK(!store.contains("a") && !store.contains("b"));
        CHECK(store.tier_of("c") == Tier::Warm);
        Capture capture;
        CHECK_STATUS(read_key(store, "c", capture), Status::Ok);
        EXPECT_BYTES(capture.bytes, c, "protected warm survives failed spill");
        exp.hits = 1;
        EXPECT_METRICS(store, exp, "dropped warm victims leave no cold entry");
    }
}

}  // namespace

int main() {
    TempRoot temp;
    test_construction_and_validation(temp.path);
    test_explicit_transitions(temp.path);
    test_lru_eviction(temp.path);
    test_hot_pinning_and_pressure(temp.path);
    test_missing_spill_dir_and_recovery(temp.path);
    test_spill_write_faults(temp.path);
    test_readback_failures_and_budget_blocked_loads(temp.path);
    test_remove_clear_and_cleanup_failures(temp.path);
    test_overflow_zero_budget_and_allocation_failure(temp.path);
    test_determinism(temp.path);
    test_cancel_and_close_semantics(temp.path);
    test_watermark_hysteresis(temp.path);
    test_watermark_pinning_and_failures(temp.path);

    // Verify the test-owned temp tree is removable and delete it explicitly.
    std::error_code ec;
    const fs::path root_path = temp.path;
    fs::remove_all(root_path, ec);
    ++g_checks;
    if (ec || fs::exists(root_path)) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: temp root was not fully cleaned up\n");
    }
    std::printf("captraw_core_memory_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
