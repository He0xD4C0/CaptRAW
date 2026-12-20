// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// BufferStore: single-threaded hot/warm/cold pixel-buffer prototype for Core.
// It has no ART, GPU, kernel, threading or IPC dependency.
//
// Ownership and policy summary (detailed per-method comments below):
//   * The store owns copies of every buffer and every key. `data` passed to
//     add() is only borrowed for the duration of that call.
//   * Hot entries are pinned/in-use: budget pressure never evicts or demotes
//     them. release() unpins a hot entry and turns it into warm.
//   * Warm entries live in RAM and are evictable. The replacement policy is
//     LRU with a unique monotonic last-use stamp, so victim choice is total
//     and deterministic. Under budget pressure (or when RAM usage exceeds
//     the configured high watermark) the least-recently-used warm victims
//     are spilled to the caller-provided spill directory until RAM usage is
//     at or below the low watermark (or no evictable warm entry remains); if
//     a spill write fails, that victim is dropped instead (the operation
//     still succeeds because warm data is only a cache).
//   * Cold entries are not resident in RAM. They are backed by one spill file
//     each: `spill_dir / "captraw-buffer-<n>.spill"` (raw payload bytes only),
//     where <n> is a never-reused counter. The store never creates the spill
//     directory and never writes anywhere else. A cold read-back verifies the
//     file size and an in-memory FNV-1a 64-bit checksum before the entry becomes
//     warm/hot again.
//   * Data pointers are handed out only through the ReadVisitor callback of
//     get(); the view is borrowed for the duration of that callback only and
//     must not be retained. Do not call back into the same BufferStore from a
//     visitor or from the spill fault hook.
//   * Every add()/promote()/get() that returns Ok leaves hot+warm bytes at or
//     below ram_budget_bytes. With watermarks configured below the budget,
//     those operations, release(), and set_watermarks() also evict warm
//     entries to the low watermark whenever usage exceeds the high watermark;
//     pinned hot entries can keep usage above the low/high watermark, but the
//     hard ram_budget_bytes invariant is never relaxed. Budget arithmetic is
//     overflow-checked and no single entry may exceed the whole RAM budget
//     (even in the cold tier, because such an entry could never be loaded
//     back).
//   * clear() removes all RAM entries and deletes every spill file owned by
//     the store. If a deletion fails, the affected cold entries/files stay
//     accounted, the paths are reported through undeleted_paths, and
//     CleanupFailed is returned. Already-absent files count as removed.
//   * The destructor performs the same cleanup best-effort and ignores errors;
//     call clear() explicitly when cleanup failures must be observed.
//   * Not thread-safe. All calls must be externally serialized.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace captraw::core {

// A valid key is 1..kMaxKeyBytes bytes, each in the printable non-space ASCII
// range 0x21..0x7E. Keys are byte strings (no implicit normalization).
constexpr std::size_t kMaxKeyBytes = 256;

enum class Tier : std::uint8_t {
    Hot = 0,   // resident in RAM and pinned (not evictable until release())
    Warm = 1,  // resident in RAM and evictable (LRU)
    Cold = 2,  // backed by a spill file, not resident in RAM
};

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidKey,           // key violates the key rule above
    InvalidArgument,      // null data, unknown Tier value, empty visitor, ...
    EmptyBuffer,          // add() with size_bytes == 0
    DuplicateKey,         // add() for a key that already exists
    NotFound,             // key absent (get() also counts this as a miss)
    BudgetExhausted,      // entry larger than budget, or cannot make room
    InvalidState,         // operation not valid for the entry's current tier
    SpillDirUnavailable,  // spill directory missing, not a directory, unknown
    IoError,              // spill write/read/integrity failure
    CleanupFailed,        // one or more spill files could not be deleted
    AllocationFailed,     // RAM allocation failed, or entry exceeds PTRDIFF_MAX
};

// Human-readable static name for every Status value (never null).
const char* status_name(Status status) noexcept;

// Current occupancy, historical peaks, and cumulative event counters.
// "Current" fields describe the state right now; all other fields are
// cumulative for the lifetime of the store and are NOT reset by clear().
// Peaks are sampled at operation boundaries (after a mutating call returns),
// never at hidden intermediate points inside a single call.
struct Metrics {
    std::uint64_t ram_budget_bytes = 0;
    std::uint64_t hot_bytes = 0;            // current hot occupancy
    std::uint64_t warm_bytes = 0;           // current warm occupancy
    std::uint64_t cold_bytes = 0;           // current sum of cold entry sizes
    std::uint64_t peak_ram_bytes = 0;       // max(hot_bytes + warm_bytes) observed
    std::uint64_t peak_cold_bytes = 0;      // max(cold_bytes) observed
    std::uint64_t hits = 0;                 // get() calls that invoked the visitor
    std::uint64_t misses = 0;               // get() calls that returned NotFound
    std::uint64_t promotions = 0;           // transitions Cold -> Warm/Hot
    std::uint64_t demotions = 0;            // transitions Warm -> Cold
    std::uint64_t evictions = 0;            // warm victims removed under budget/watermark pressure
    std::uint64_t eviction_drops = 0;       // subset of evictions discarded (spill failed)
    std::uint64_t spills = 0;               // successful spill file writes
    std::uint64_t spill_failures = 0;       // failed spill write attempts
    std::uint64_t readbacks = 0;            // successful Cold -> RAM reads
    std::uint64_t readback_failures = 0;    // failed Cold -> RAM reads (entry dropped)
    std::uint64_t cleanup_failures = 0;     // failed spill file deletions
};

// Called by get() on a hit with a borrowed, read-only view of the entry bytes.
// The pointer is valid only until the callback returns. Do not retain it and
// do not call back into the same BufferStore from inside the callback.
using ReadVisitor =
    std::function<void(const std::uint8_t* data, std::size_t size_bytes)>;

class BufferStore {
public:
    // Deterministic spill-write fault injection for tests. The hook is called
    // immediately before each spill file write with the final destination path
    // and payload size. std::nullopt means "no injected fault". A returned
    // value n asks the store to really write the first min(n, size_bytes)
    // bytes and then fail the write with IoError, running the normal failure
    // cleanup. The hook is never required by production callers; an empty
    // function performs only real I/O. Exceptions thrown by the hook are
    // treated as an injected fault before any byte is written.
    using SpillFaultHook = std::function<std::optional<std::uint64_t>(
        const std::filesystem::path& path, std::uint64_t size_bytes)>;

    // Requires a non-empty spill directory path. The directory is NOT created
    // or probed here: RAM-only workloads work without it, and cold operations
    // fail with SpillDirUnavailable until the caller creates it. Throws
    // std::invalid_argument if spill_dir is empty.
    BufferStore(std::uint64_t ram_budget_bytes, std::filesystem::path spill_dir);
    ~BufferStore();

    BufferStore(const BufferStore&) = delete;
    BufferStore& operator=(const BufferStore&) = delete;
    BufferStore(BufferStore&&) = delete;
    BufferStore& operator=(BufferStore&&) = delete;

    // Adds a new entry, copying size_bytes bytes from data (borrowed only for
    // this call). Validation order: InvalidKey, EmptyBuffer, InvalidArgument
    // (data == null / unknown tier), DuplicateKey, BudgetExhausted (single
    // entry larger than the RAM budget), then, for Hot/Warm, BudgetExhausted
    // if existing evictable warm bytes cannot make enough room. Hot/Warm
    // entries are allocated before any victim is touched, so an allocation
    // failure changes nothing. Cold entries are written directly to a spill
    // file; a failed write leaves no entry, no accounting and no partial file
    // (if deleting the partial file also fails, its path is remembered as an
    // orphan and cleanup_failures is incremented).
    Status add(std::string_view key, Tier tier, const std::uint8_t* data,
               std::size_t size_bytes);

    // Reads an entry. Validation order: InvalidKey, InvalidArgument (empty
    // visitor), lookup. Returns NotFound (and increments misses) when absent.
    // A cold hit is first read back into RAM as warm, evicting LRU warm
    // victims if needed; if RAM cannot be made available without touching hot
    // entries, returns BudgetExhausted and leaves the cold entry untouched
    // (neither a hit nor a miss is counted). On a successful read the visitor
    // is invoked exactly once with a view valid only for that call, hits is
    // incremented and Ok is returned. An exception thrown by the visitor
    // propagates; the store remains consistent and the hit is already counted.
    Status get(std::string_view key, const ReadVisitor& visitor);

    // Explicitly loads a cold entry into RAM as Warm or Hot (Hot pins it).
    // Order: InvalidKey; InvalidArgument unless target is Warm or Hot;
    // NotFound; InvalidState unless the entry is Cold; BudgetExhausted if
    // warm victims cannot free enough RAM. On success promotions and
    // readbacks are incremented and the spill file is deleted (best-effort:
    // a failed delete becomes a tracked orphan and increments
    // cleanup_failures without failing the promotion).
    Status promote(std::string_view key, Tier target);

    // Explicitly moves a warm entry to cold by writing its spill file.
    // Order: InvalidKey, NotFound, InvalidState unless tier == Warm. If the
    // write fails, the entry stays warm and intact, and spill_failures is
    // incremented; nothing is counted as spilled or cold.
    Status demote(std::string_view key);

    // Unpins a hot entry and turns it into warm (marked most-recently-used).
    // If RAM usage then exceeds the high watermark, warm victims (LRU first;
    // possibly the released entry after newer warm entries) are spilled or
    // dropped until usage <= low watermark or no warm entry remains. Order:
    // InvalidKey, NotFound, InvalidState unless tier == Hot; still returns Ok
    // when watermark pressure spills/drops warm entries.
    Status release(std::string_view key);

    // Removes an entry from any tier. Hot/Warm buffers are freed immediately.
    // For a cold entry the spill file is deleted first; if deletion fails the
    // entry stays cold and accounted, cleanup_failures is incremented and
    // CleanupFailed is returned. Removing a cold entry whose file is already
    // absent succeeds.
    Status remove(std::string_view key);

    // "Session close": frees all RAM entries and deletes all owned spill files
    // (tracked cold entries and orphaned files). If undeleted_paths is
    // non-null it is cleared first; every path whose deletion failed is
    // appended to it. Failed cold entries remain in the store as cold entries
    // with their bytes still accounted. Returns Ok only when no entries and
    // no orphan files remain; otherwise CleanupFailed. Never touches files in
    // the spill directory that the store did not create. Cumulative counters
    // and peaks are preserved.
    Status clear(std::vector<std::filesystem::path>* undeleted_paths = nullptr);

    // Observability helpers. They never mutate the store or its LRU state.
    bool contains(std::string_view key) const;
    std::optional<Tier> tier_of(std::string_view key) const;
    Metrics metrics() const;
    std::uint64_t ram_budget_bytes() const noexcept;
    std::uint64_t high_watermark_bytes() const noexcept;
    std::uint64_t low_watermark_bytes() const noexcept;

    // Configures high/low watermarks (defaults: both equal to the RAM budget).
    // Validation order: InvalidArgument unless low_bytes <= high_bytes <=
    // ram_budget_bytes; rejection leaves both values and all entries
    // unchanged. On success, if current hot+warm usage exceeds high_bytes,
    // evictable warm entries are spilled (or dropped on spill failure) in LRU
    // order until usage <= low_bytes or no warm entry remains; pinned hot
    // entries and new/protected entries are never evicted. Returns Ok even if
    // hot entries alone keep usage above the watermark.
    Status set_watermarks(std::uint64_t high_bytes,
                          std::uint64_t low_bytes);

    // Installs or clears (empty function) the test fault hook described above.
    void set_spill_fault_hook(SpillFaultHook hook);

private:
    struct Entry {
        Tier tier = Tier::Warm;
        std::uint64_t size_bytes = 0;
        std::unique_ptr<std::uint8_t[]> buffer;  // non-null iff Hot or Warm
        std::uint64_t last_use = 0;              // unique LRU stamp
        std::uint64_t checksum = 0;              // FNV-1a 64 of cold payload
        std::filesystem::path spill_file;        // non-empty iff Cold
    };

    struct Usage {
        std::uint64_t hot = 0;
        std::uint64_t warm = 0;
        std::uint64_t cold = 0;
    };

    struct Counters {
        std::uint64_t hits = 0;
        std::uint64_t misses = 0;
        std::uint64_t promotions = 0;
        std::uint64_t demotions = 0;
        std::uint64_t evictions = 0;
        std::uint64_t eviction_drops = 0;
        std::uint64_t spills = 0;
        std::uint64_t spill_failures = 0;
        std::uint64_t readbacks = 0;
        std::uint64_t readback_failures = 0;
        std::uint64_t cleanup_failures = 0;
    };

    using Map = std::map<std::string, Entry, std::less<>>;

    Usage usage() const noexcept;
    std::uint64_t ram_used() const noexcept;
    std::uint64_t warm_evictable_bytes() const noexcept;
    std::uint64_t required_eviction_bytes(std::uint64_t incoming_bytes) const noexcept;
    void refresh_peaks() noexcept;
    std::filesystem::path next_spill_path();
    Status write_spill_for_data(const std::uint8_t* data, std::uint64_t size_bytes,
                                std::filesystem::path& out_path,
                                std::uint64_t& out_checksum);
    Status spill_entry_to_cold(Entry& entry);
    void evict_to_target(std::string_view protected_key);
    Status load_cold_entry(Map::iterator it, Tier target);
    void remove_or_orphan(const std::filesystem::path& path);

    std::uint64_t ram_budget_ = 0;
    std::uint64_t high_watermark_ = 0;
    std::uint64_t low_watermark_ = 0;
    std::filesystem::path spill_dir_;
    Map entries_;
    std::uint64_t use_clock_ = 0;
    std::uint64_t next_file_id_ = 1;
    std::uint64_t peak_ram_ = 0;
    std::uint64_t peak_cold_ = 0;
    Counters counters_{};
    std::vector<std::filesystem::path> orphan_files_;
    SpillFaultHook spill_fault_hook_;
};

}  // namespace captraw::core
