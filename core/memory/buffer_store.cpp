// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors

#include "buffer_store.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace captraw::core {
namespace {

constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x00000100000001B3ULL;

std::uint64_t checksum_bytes(const std::uint8_t* data,
                             std::uint64_t size_bytes) noexcept {
    std::uint64_t hash = kFnvOffset;
    for (std::uint64_t i = 0; i < size_bytes; ++i) {
        hash ^= static_cast<std::uint64_t>(data[i]);
        hash *= kFnvPrime;
    }
    return hash;
}

bool is_valid_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > kMaxKeyBytes) {
        return false;
    }
    for (const char ch : key) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte < 0x21u || byte > 0x7Eu) {
            return false;
        }
    }
    return true;
}

bool is_valid_tier(Tier tier) noexcept {
    return tier == Tier::Hot || tier == Tier::Warm || tier == Tier::Cold;
}

// Reads exactly expected_size bytes from a spill file and verifies both the
// byte count and the stored checksum. `out_buffer` must have room for
// expected_size bytes. Any OS, size or integrity problem is Status::IoError.
Status read_spill_file(const std::filesystem::path& path,
                       std::uint64_t expected_size, std::uint64_t expected_checksum,
                       std::uint8_t* out_buffer) {
    std::error_code ec;
    const std::uintmax_t on_disk = std::filesystem::file_size(path, ec);
    if (ec || on_disk != static_cast<std::uintmax_t>(expected_size)) {
        return Status::IoError;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return Status::IoError;
    }
    std::uint64_t total = 0;
    while (total < expected_size) {
        const std::uint64_t remaining = expected_size - total;
        const std::uint64_t chunk =
            std::min<std::uint64_t>(remaining, 1ULL << 30);
        in.read(reinterpret_cast<char*>(out_buffer + total),
                static_cast<std::streamsize>(chunk));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        total += static_cast<std::uint64_t>(got);
    }
    if (total != expected_size) {
        return Status::IoError;
    }
    if (in.peek() != std::ifstream::traits_type::eof()) {
        return Status::IoError;
    }
    if (checksum_bytes(out_buffer, expected_size) != expected_checksum) {
        return Status::IoError;
    }
    return Status::Ok;
}

}  // namespace

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidKey: return "InvalidKey";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::EmptyBuffer: return "EmptyBuffer";
        case Status::DuplicateKey: return "DuplicateKey";
        case Status::NotFound: return "NotFound";
        case Status::BudgetExhausted: return "BudgetExhausted";
        case Status::InvalidState: return "InvalidState";
        case Status::SpillDirUnavailable: return "SpillDirUnavailable";
        case Status::IoError: return "IoError";
        case Status::CleanupFailed: return "CleanupFailed";
        case Status::AllocationFailed: return "AllocationFailed";
    }
    return "Unknown";
}

BufferStore::BufferStore(std::uint64_t ram_budget_bytes,
                         std::filesystem::path spill_dir)
    : ram_budget_(ram_budget_bytes), high_watermark_(ram_budget_bytes),
      low_watermark_(ram_budget_bytes), spill_dir_(std::move(spill_dir)) {
    if (spill_dir_.empty()) {
        throw std::invalid_argument(
            "BufferStore requires a non-empty spill directory");
    }
}

BufferStore::~BufferStore() {
    // Best-effort cleanup: RAM is freed by member destructors, owned spill
    // files and tracked orphans are deleted when possible. Errors are ignored
    // here; callers that need to observe them must call clear() explicitly.
    try {
        (void)clear(nullptr);
    } catch (...) {
    }
}

BufferStore::Usage BufferStore::usage() const noexcept {
    Usage u{};
    for (const auto& item : entries_) {
        const Entry& entry = item.second;
        if (entry.tier == Tier::Hot) {
            u.hot += entry.size_bytes;
        } else if (entry.tier == Tier::Warm) {
            u.warm += entry.size_bytes;
        } else {
            u.cold += entry.size_bytes;
        }
    }
    return u;
}

std::uint64_t BufferStore::ram_used() const noexcept {
    const Usage u = usage();
    return u.hot + u.warm;
}

std::uint64_t BufferStore::warm_evictable_bytes() const noexcept {
    std::uint64_t total = 0;
    for (const auto& item : entries_) {
        if (item.second.tier == Tier::Warm) {
            total += item.second.size_bytes;
        }
    }
    return total;
}

std::uint64_t BufferStore::required_eviction_bytes(
    std::uint64_t incoming_bytes) const noexcept {
    const std::uint64_t used = ram_used();
    if (used > ram_budget_) {
        // Defensive: the invariant keeps this unreachable. Report that the
        // whole incoming size must be freed rather than underflowing.
        return incoming_bytes;
    }
    const std::uint64_t available = ram_budget_ - used;
    return incoming_bytes > available ? incoming_bytes - available : 0;
}

void BufferStore::refresh_peaks() noexcept {
    const Usage u = usage();
    const std::uint64_t ram = u.hot + u.warm;
    if (ram > peak_ram_) {
        peak_ram_ = ram;
    }
    if (u.cold > peak_cold_) {
        peak_cold_ = u.cold;
    }
}

std::filesystem::path BufferStore::next_spill_path() {
    return spill_dir_ /
           ("captraw-buffer-" + std::to_string(next_file_id_++) + ".spill");
}

Status BufferStore::write_spill_for_data(const std::uint8_t* data,
                                         std::uint64_t size_bytes,
                                         std::filesystem::path& out_path,
                                         std::uint64_t& out_checksum) {
    const std::filesystem::path path = next_spill_path();

    std::error_code ec;
    const std::filesystem::file_status dir_status =
        std::filesystem::status(spill_dir_, ec);
    if (ec || !std::filesystem::is_directory(dir_status)) {
        ++counters_.spill_failures;
        return Status::SpillDirUnavailable;
    }

    std::optional<std::uint64_t> injected;
    if (spill_fault_hook_) {
        try {
            injected = spill_fault_hook_(path, size_bytes);
        } catch (...) {
            injected = std::uint64_t{0};
        }
    }
    const bool fault = injected.has_value();
    const std::uint64_t limit =
        fault ? std::min<std::uint64_t>(*injected, size_bytes) : size_bytes;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        ++counters_.spill_failures;
        return Status::IoError;
    }

    bool ok = true;
    if (limit > 0) {
        out.write(reinterpret_cast<const char*>(data),
                  static_cast<std::streamsize>(limit));
        if (!out) {
            ok = false;
        }
    }
    if (fault) {
        ok = false;
        out.close();
    } else {
        out.flush();
        if (!out) {
            ok = false;
        }
        out.close();
        if (out.fail()) {
            ok = false;
        }
    }

    if (!ok) {
        // Never leave a tracked partial file behind: the spill did not happen.
        // If the partial file itself cannot be deleted, remember it as an
        // orphan so clear()/the destructor retries and reports it.
        ec.clear();
        std::filesystem::remove(path, ec);
        if (ec) {
            ++counters_.cleanup_failures;
            orphan_files_.push_back(path);
        }
        ++counters_.spill_failures;
        return Status::IoError;
    }

    out_path = path;
    out_checksum = checksum_bytes(data, size_bytes);
    ++counters_.spills;
    return Status::Ok;
}

Status BufferStore::spill_entry_to_cold(Entry& entry) {
    if (entry.tier != Tier::Warm || !entry.buffer) {
        return Status::InvalidState;  // internal precondition; unreachable
    }
    std::filesystem::path path;
    std::uint64_t checksum = 0;
    const Status status = write_spill_for_data(
        entry.buffer.get(), entry.size_bytes, path, checksum);
    if (status != Status::Ok) {
        // The warm entry (RAM buffer, tier, accounting) is untouched.
        return status;
    }
    entry.buffer.reset();
    entry.tier = Tier::Cold;
    entry.spill_file = std::move(path);
    entry.checksum = checksum;
    return Status::Ok;
}

void BufferStore::evict_to_target(std::string_view protected_key) {
    // Callers enforce the hard budget feasibility where required; high
    // watermark pressure is opportunistic and stops when no evictable warm
    // victim remains. Every iteration either moves a warm victim out of RAM
    // (successful spill) or erases it, so the loop terminates.
    if (ram_used() <= high_watermark_) {
        return;
    }
    // Hysteresis: once high is crossed, return to at or below low (or stop
    // when only pinned/protected warm entries remain), not merely below high.
    while (ram_used() > low_watermark_) {
        auto victim = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            const Entry& candidate = it->second;
            if (candidate.tier != Tier::Warm) {
                continue;
            }
            if (std::string_view(it->first) == protected_key) {
                continue;
            }
            if (victim == entries_.end() ||
                candidate.last_use < victim->second.last_use) {
                victim = it;
            }
        }
        if (victim == entries_.end()) {
            break;  // unreachable with correct feasibility checks
        }
        const Status status = spill_entry_to_cold(victim->second);
        ++counters_.evictions;
        if (status == Status::Ok) {
            ++counters_.demotions;
        } else {
            // Warm data is only a cache: a failed spill drops this victim and
            // lets the operation that needs RAM proceed.
            ++counters_.eviction_drops;
            entries_.erase(victim);
        }
    }
}

Status BufferStore::load_cold_entry(Map::iterator it, Tier target) {
    Entry& entry = it->second;
    if (entry.tier != Tier::Cold) {
        return Status::InvalidState;  // internal precondition; unreachable
    }
    const std::uint64_t size = entry.size_bytes;

    // Allocate before touching anything: allocation failure leaves the cold
    // entry intact and is not a read-back failure.
    std::unique_ptr<std::uint8_t[]> buffer;
    try {
        buffer.reset(new std::uint8_t[static_cast<std::size_t>(size)]);
    } catch (const std::bad_alloc&) {
        return Status::AllocationFailed;
    } catch (const std::length_error&) {
        return Status::AllocationFailed;
    }

    const Status read_status =
        read_spill_file(entry.spill_file, size, entry.checksum, buffer.get());
    if (read_status != Status::Ok) {
        // The backing file is missing, truncated, unreadable or corrupt: the
        // cached bytes cannot be trusted, so drop the broken entry (and its
        // file, best-effort). Other entries are untouched.
        ++counters_.readback_failures;
        const std::filesystem::path broken_path = entry.spill_file;
        entries_.erase(it);
        remove_or_orphan(broken_path);
        refresh_peaks();
        return read_status;
    }

    const std::filesystem::path old_path = entry.spill_file;
    entry.buffer = std::move(buffer);
    entry.tier = target;
    entry.spill_file.clear();
    entry.checksum = 0;
    entry.last_use = ++use_clock_;

    // The entry now counts toward RAM; make room by evicting other warm
    // entries, never the entry being promoted.
    evict_to_target(it->first);
    ++counters_.promotions;
    ++counters_.readbacks;
    remove_or_orphan(old_path);
    refresh_peaks();
    return Status::Ok;
}

void BufferStore::remove_or_orphan(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec) {
        ++counters_.cleanup_failures;
        orphan_files_.push_back(path);
    }
}

Status BufferStore::add(std::string_view key, Tier tier,
                        const std::uint8_t* data, std::size_t size_bytes) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    if (size_bytes == 0) {
        return Status::EmptyBuffer;
    }
    if (data == nullptr || !is_valid_tier(tier)) {
        return Status::InvalidArgument;
    }
    if (entries_.find(key) != entries_.end()) {
        return Status::DuplicateKey;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(size_bytes);
    if (size > ram_budget_) {
        return Status::BudgetExhausted;
    }
    std::string owned_key;
    try {
        owned_key.assign(key.data(), key.size());
    } catch (const std::bad_alloc&) {
        return Status::AllocationFailed;
    }

    if (tier == Tier::Cold) {
        // A single byte object larger than PTRDIFF_MAX is not representable;
        // reject before spill instead of relying on allocator failure
        // behavior (which sanitizers may abort on rather than throw).
        if (size > static_cast<std::uint64_t>(
                       std::numeric_limits<std::ptrdiff_t>::max())) {
            return Status::AllocationFailed;
        }
        // Reserve the map node before writing: if either allocation or the
        // write fails, no entry and no accounting are left behind.
        Entry placeholder;
        placeholder.tier = Tier::Cold;
        placeholder.size_bytes = size;
        placeholder.last_use = ++use_clock_;
        Map::iterator inserted = entries_.end();
        try {
            inserted = entries_.emplace(owned_key, std::move(placeholder)).first;
        } catch (const std::bad_alloc&) {
            return Status::AllocationFailed;
        }
        std::filesystem::path path;
        std::uint64_t checksum = 0;
        const Status status = write_spill_for_data(data, size, path, checksum);
        if (status != Status::Ok) {
            entries_.erase(inserted);
            return status;
        }
        inserted->second.spill_file = std::move(path);
        inserted->second.checksum = checksum;
        refresh_peaks();
        return Status::Ok;
    }

    // Hot/Warm: feasibility first, so an impossible request never evicts
    // anything. Only existing warm entries (not the new entry) count.
    if (warm_evictable_bytes() < required_eviction_bytes(size)) {
        return Status::BudgetExhausted;
    }
    // Budget arithmetic above must win for overflowing sizes; once the
    // request is feasible, reject unrepresentable objects before `new[]`.
    if (size > static_cast<std::uint64_t>(
                   std::numeric_limits<std::ptrdiff_t>::max())) {
        return Status::AllocationFailed;
    }
    std::unique_ptr<std::uint8_t[]> buffer;
    try {
        buffer.reset(new std::uint8_t[size_bytes]);
    } catch (const std::bad_alloc&) {
        return Status::AllocationFailed;
    } catch (const std::length_error&) {
        return Status::AllocationFailed;
    }
    std::memcpy(buffer.get(), data, size_bytes);

    Entry entry;
    entry.tier = tier;
    entry.size_bytes = size;
    entry.buffer = std::move(buffer);
    entry.last_use = ++use_clock_;
    try {
        entries_.emplace(owned_key, std::move(entry));
    } catch (const std::bad_alloc&) {
        // Nothing was evicted yet: the map insertion happens before victims
        // are selected, so the store is exactly as it was before the call.
        return Status::AllocationFailed;
    }
    evict_to_target(key);
    refresh_peaks();
    return Status::Ok;
}

Status BufferStore::get(std::string_view key, const ReadVisitor& visitor) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    if (!visitor) {
        return Status::InvalidArgument;
    }
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        ++counters_.misses;
        return Status::NotFound;
    }
    if (it->second.tier == Tier::Cold) {
        if (warm_evictable_bytes() <
            required_eviction_bytes(it->second.size_bytes)) {
            return Status::BudgetExhausted;
        }
        const Status status = load_cold_entry(it, Tier::Warm);
        if (status != Status::Ok) {
            return status;
        }
    }
    Entry& entry = it->second;
    entry.last_use = ++use_clock_;
    ++counters_.hits;
    visitor(entry.buffer.get(), static_cast<std::size_t>(entry.size_bytes));
    return Status::Ok;
}

Status BufferStore::promote(std::string_view key, Tier target) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    if (target != Tier::Warm && target != Tier::Hot) {
        return Status::InvalidArgument;
    }
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return Status::NotFound;
    }
    if (it->second.tier != Tier::Cold) {
        return Status::InvalidState;
    }
    if (warm_evictable_bytes() <
        required_eviction_bytes(it->second.size_bytes)) {
        return Status::BudgetExhausted;
    }
    return load_cold_entry(it, target);
}

Status BufferStore::demote(std::string_view key) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return Status::NotFound;
    }
    if (it->second.tier != Tier::Warm) {
        // Hot entries are pinned: release() first. Cold entries are already cold.
        return Status::InvalidState;
    }
    const Status status = spill_entry_to_cold(it->second);
    if (status != Status::Ok) {
        return status;
    }
    ++counters_.demotions;
    refresh_peaks();
    return Status::Ok;
}

Status BufferStore::release(std::string_view key) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return Status::NotFound;
    }
    if (it->second.tier != Tier::Hot) {
        return Status::InvalidState;
    }
    it->second.tier = Tier::Warm;
    it->second.last_use = ++use_clock_;
    evict_to_target(std::string_view{});
    refresh_peaks();
    return Status::Ok;
}

Status BufferStore::remove(std::string_view key) {
    if (!is_valid_key(key)) {
        return Status::InvalidKey;
    }
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return Status::NotFound;
    }
    if (it->second.tier == Tier::Cold) {
        std::error_code ec;
        std::filesystem::remove(it->second.spill_file, ec);
        if (ec) {
            // The file is still there, so the entry stays cold and accounted.
            ++counters_.cleanup_failures;
            return Status::CleanupFailed;
        }
    }
    entries_.erase(it);
    refresh_peaks();
    return Status::Ok;
}

Status BufferStore::clear(std::vector<std::filesystem::path>* undeleted_paths) {
    if (undeleted_paths != nullptr) {
        undeleted_paths->clear();
    }
    std::error_code ec;
    for (auto it = entries_.begin(); it != entries_.end();) {
        Entry& entry = it->second;
        if (entry.tier != Tier::Cold) {
            it = entries_.erase(it);
            continue;
        }
        ec.clear();
        (void)std::filesystem::remove(entry.spill_file, ec);
        if (ec) {
            // Report the undeleted file and keep the cold entry accounted so
            // that cold_bytes and the store's contents still match the disk.
            ++counters_.cleanup_failures;
            if (undeleted_paths != nullptr) {
                undeleted_paths->push_back(entry.spill_file);
            }
            ++it;
        } else {
            it = entries_.erase(it);
        }
    }

    std::vector<std::filesystem::path> still_orphaned;
    for (const std::filesystem::path& path : orphan_files_) {
        ec.clear();
        (void)std::filesystem::remove(path, ec);
        if (ec) {
            ++counters_.cleanup_failures;
            if (undeleted_paths != nullptr) {
                undeleted_paths->push_back(path);
            }
            still_orphaned.push_back(path);
        }
    }
    orphan_files_.swap(still_orphaned);

    refresh_peaks();
    return (entries_.empty() && orphan_files_.empty()) ? Status::Ok
                                                       : Status::CleanupFailed;
}

bool BufferStore::contains(std::string_view key) const {
    if (!is_valid_key(key)) {
        return false;
    }
    return entries_.find(key) != entries_.end();
}

std::optional<Tier> BufferStore::tier_of(std::string_view key) const {
    if (!is_valid_key(key)) {
        return std::nullopt;
    }
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    return it->second.tier;
}

Metrics BufferStore::metrics() const {
    const Usage u = usage();
    Metrics m{};
    m.ram_budget_bytes = ram_budget_;
    m.hot_bytes = u.hot;
    m.warm_bytes = u.warm;
    m.cold_bytes = u.cold;
    m.peak_ram_bytes = peak_ram_;
    m.peak_cold_bytes = peak_cold_;
    m.hits = counters_.hits;
    m.misses = counters_.misses;
    m.promotions = counters_.promotions;
    m.demotions = counters_.demotions;
    m.evictions = counters_.evictions;
    m.eviction_drops = counters_.eviction_drops;
    m.spills = counters_.spills;
    m.spill_failures = counters_.spill_failures;
    m.readbacks = counters_.readbacks;
    m.readback_failures = counters_.readback_failures;
    m.cleanup_failures = counters_.cleanup_failures;
    return m;
}

std::uint64_t BufferStore::ram_budget_bytes() const noexcept {
    return ram_budget_;
}

std::uint64_t BufferStore::high_watermark_bytes() const noexcept {
    return high_watermark_;
}

std::uint64_t BufferStore::low_watermark_bytes() const noexcept {
    return low_watermark_;
}

Status BufferStore::set_watermarks(std::uint64_t high_bytes,
                                   std::uint64_t low_bytes) {
    if (high_bytes > ram_budget_ || low_bytes > high_bytes) {
        return Status::InvalidArgument;
    }
    high_watermark_ = high_bytes;
    low_watermark_ = low_bytes;
    evict_to_target(std::string_view{});
    refresh_peaks();
    return Status::Ok;
}

void BufferStore::set_spill_fault_hook(SpillFaultHook hook) {
    spill_fault_hook_ = std::move(hook);
}

}  // namespace captraw::core
