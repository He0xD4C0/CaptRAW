// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Platform physical-memory probe + explicit ResourceBudget planner CLI.
// GPU shared memory is an explicit caller input. Electron/Shell RSS can be
// passed explicitly, measured for explicit PIDs via --electron-rss-pid,
// summed over a caller-specified process tree via --electron-process-tree, or
// matched by executable/comm name via --electron-process-name.
// This tool does not discover GPU adapters.
#include "resource_budget.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <psapi.h>
#  include <tlhelp32.h>
#  include <dxgi.h>
#elif defined(__linux__)
#  include <sys/sysinfo.h>
#endif

namespace {

struct MemorySnapshot {
    bool ok = false;
    const char* platform = "unsupported";
    std::uint64_t total_bytes = 0;
    std::uint64_t available_bytes = 0;
};

std::uint64_t satAdd(std::uint64_t a, std::uint64_t b) {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    return b > kMax - a ? kMax : a + b;
}

#if defined(__linux__)
std::uint64_t satMul(std::uint64_t a, std::uint64_t b) {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    if (a == 0 || b == 0) return 0;
    return a > kMax / b ? kMax : a * b;
}
#endif

MemorySnapshot probeMemory() {
    MemorySnapshot out;
#if defined(_WIN32)
    out.platform = "windows";
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return out;
    out.total_bytes = status.ullTotalPhys;
    out.available_bytes = status.ullAvailPhys;
    out.ok = true;
#elif defined(__linux__)
    out.platform = "linux";
    // Prefer /proc/meminfo MemAvailable (includes reclaimable page cache).
    std::ifstream info("/proc/meminfo");
    std::string line;
    std::uint64_t total_kb = 0;
    std::uint64_t available_kb = 0;
    bool have_total = false;
    bool have_available = false;
    if (info) {
        while (std::getline(info, line)) {
            unsigned long long kb = 0;
            if (std::sscanf(line.c_str(), "MemTotal: %llu kB", &kb) == 1) {
                total_kb = static_cast<std::uint64_t>(kb);
                have_total = true;
            } else if (std::sscanf(line.c_str(), "MemAvailable: %llu kB",
                                   &kb) == 1) {
                available_kb = static_cast<std::uint64_t>(kb);
                have_available = true;
            }
            if (have_total && have_available) break;
        }
    }
    if (have_total && have_available) {
        out.total_bytes = satMul(total_kb, 1024u);
        out.available_bytes = std::min(satMul(available_kb, 1024u),
                                       out.total_bytes);
        out.ok = true;
        return out;
    }
    struct sysinfo si {};
    if (sysinfo(&si) != 0) return out;
    const std::uint64_t unit = static_cast<std::uint64_t>(si.mem_unit);
    out.total_bytes = satMul(static_cast<std::uint64_t>(si.totalram), unit);
    const std::uint64_t free_bytes =
        satAdd(static_cast<std::uint64_t>(si.freeram),
               static_cast<std::uint64_t>(si.bufferram));
    out.available_bytes =
        std::min(satMul(free_bytes, unit), out.total_bytes);
    out.ok = true;
#endif
    return out;
}

bool probeProcessRss(std::uint64_t pid, std::uint64_t& rss_bytes) {
    rss_bytes = 0;
#if defined(_WIN32)
    if (pid == 0 || pid > 0xFFFFFFFFULL) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION |
                                     PROCESS_VM_READ,
                                 FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return false;
    PROCESS_MEMORY_COUNTERS counters{};
    const BOOL ok = GetProcessMemoryInfo(
        process, &counters, static_cast<DWORD>(sizeof(counters)));
    CloseHandle(process);
    if (!ok) return false;
    rss_bytes = static_cast<std::uint64_t>(counters.WorkingSetSize);
    return true;
#elif defined(__linux__)
    if (pid == 0) return false;
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    if (!status) return false;
    std::string line;
    while (std::getline(status, line)) {
        unsigned long long kb = 0;
        if (std::sscanf(line.c_str(), "VmRSS: %llu kB", &kb) == 1) {
            rss_bytes = satMul(static_cast<std::uint64_t>(kb), 1024u);
            return true;
        }
    }
    return false;
#else
    (void)pid;
    return false;
#endif
}

struct MeasuredRss {
    std::uint64_t pid = 0;
    std::uint64_t rss_bytes = 0;
};

struct GpuAdapterInfo {
    std::string name;
    std::uint32_t vendor_id = 0;
    std::uint32_t device_id = 0;
    std::uint64_t dedicated_video_memory_bytes = 0;
    std::uint64_t shared_system_memory_bytes = 0;
};

bool parseU64(const char* text, std::uint64_t& value);

bool collectProcessTree(std::uint64_t rootPid,
                        std::vector<std::uint64_t>& treePids) {
    treePids.clear();
#if defined(_WIN32)
    if (rootPid == 0 || rootPid > 0xFFFFFFFFULL) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> parents;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry) != FALSE) {
        do {
            parents.emplace_back(static_cast<std::uint64_t>(entry.th32ProcessID),
                                 static_cast<std::uint64_t>(entry.th32ParentProcessID));
        } while (Process32NextW(snapshot, &entry) != FALSE);
    }
    CloseHandle(snapshot);
#elif defined(__linux__)
    if (rootPid == 0) return false;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> parents;
    std::error_code ec;
    for (const auto& dir : std::filesystem::directory_iterator("/proc", ec)) {
        if (ec) return false;
        const std::string name = dir.path().filename().string();
        if (name.empty() || name.find_first_not_of("0123456789") !=
                                std::string::npos) {
            continue;
        }
        std::uint64_t pid = 0;
        if (!parseU64(name.c_str(), pid)) continue;
        std::ifstream status(dir.path() / "status");
        std::string line;
        while (std::getline(status, line)) {
            unsigned long long ppid = 0;
            if (std::sscanf(line.c_str(), "PPid: %llu", &ppid) == 1) {
                parents.emplace_back(pid, static_cast<std::uint64_t>(ppid));
                break;
            }
        }
    }
#else
    (void)rootPid;
    return false;
#endif
    std::vector<std::uint64_t> queue{rootPid};
    treePids.push_back(rootPid);
    for (std::size_t index = 0; index < queue.size(); ++index) {
        const std::uint64_t parent = queue[index];
        for (const auto& item : parents) {
            if (item.second != parent || item.first == 0) continue;
            if (std::find(treePids.begin(), treePids.end(), item.first) !=
                treePids.end()) {
                continue;
            }
            treePids.push_back(item.first);
            queue.push_back(item.first);
        }
    }
    return true;
}

bool collectProcessesByName(std::string_view name,
                            std::vector<std::uint64_t>& pids) {
    pids.clear();
    if (name.empty()) return false;
#if defined(_WIN32)
    std::string lowered(name);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry) != FALSE) {
        do {
            char utf8[260 * 4] = {};
            const int size = WideCharToMultiByte(
                CP_UTF8, 0, entry.szExeFile, -1, utf8, sizeof(utf8), nullptr,
                nullptr);
            if (size <= 1) continue;
            std::string exe(utf8, static_cast<std::size_t>(size - 1));
            std::transform(exe.begin(), exe.end(), exe.begin(),
                           [](unsigned char c) {
                               return static_cast<char>(std::tolower(c));
                           });
            if (exe == lowered) {
                pids.push_back(static_cast<std::uint64_t>(entry.th32ProcessID));
            }
        } while (Process32NextW(snapshot, &entry) != FALSE);
    }
    CloseHandle(snapshot);
#elif defined(__linux__)
    std::error_code ec;
    for (const auto& dir : std::filesystem::directory_iterator("/proc", ec)) {
        if (ec) return false;
        const std::string pidName = dir.path().filename().string();
        if (pidName.empty() || pidName.find_first_not_of("0123456789") !=
                                   std::string::npos) {
            continue;
        }
        std::ifstream comm(dir.path() / "comm");
        std::string commName;
        if (!std::getline(comm, commName)) continue;
        if (commName == name) {
            std::uint64_t pid = 0;
            if (parseU64(pidName.c_str(), pid)) pids.push_back(pid);
        }
    }
#else
    (void)name;
    return false;
#endif
    return true;
}

#if defined(__linux__)
unsigned char hexDigit(char c) {
    if (c >= '0' && c <= '9') return static_cast<unsigned char>(c - '0');
    if (c >= 'a' && c <= 'f') {
        return static_cast<unsigned char>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<unsigned char>(c - 'A' + 10);
    }
    return 0xFF;
}

bool readHexId(const std::filesystem::path& path, std::uint32_t& value) {
    std::ifstream input(path);
    std::string text;
    if (!input || !(input >> text)) return false;
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
        text.erase(0, 2);
    }
    if (text.empty() || text.size() > 8u) return false;
    std::uint32_t parsed = 0;
    for (const char c : text) {
        const unsigned char digit = hexDigit(c);
        if (digit == 0xFF) return false;
        parsed = (parsed << 4) | digit;
    }
    value = parsed;
    return true;
}
#endif

bool probeGpuAdapters(std::vector<GpuAdapterInfo>& adapters,
                      std::string& error) {
    adapters.clear();
    error.clear();
#if defined(_WIN32)
    IDXGIFactory1* factory = nullptr;
    const HRESULT create = CreateDXGIFactory1(
        __uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
    if (FAILED(create) || factory == nullptr) {
        error = "CreateDXGIFactory failed";
        return false;
    }
    for (UINT index = 0;; ++index) {
        IDXGIAdapter1* adapter = nullptr;
        const HRESULT next = factory->EnumAdapters1(index, &adapter);
        if (next == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(next) || adapter == nullptr) {
            factory->Release();
            error = "EnumAdapters failed";
            return false;
        }
        DXGI_ADAPTER_DESC1 desc{};
        const HRESULT described = adapter->GetDesc1(&desc);
        adapter->Release();
        if (FAILED(described)) {
            factory->Release();
            error = "GetDesc failed";
            return false;
        }
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) continue;
        char utf8[128 * 4] = {};
        const int size = WideCharToMultiByte(
            CP_UTF8, 0, desc.Description, -1, utf8, sizeof(utf8), nullptr,
            nullptr);
        GpuAdapterInfo info;
        info.name = size > 1 ? std::string(utf8, static_cast<std::size_t>(size - 1))
                             : std::string("unknown");
        info.vendor_id = desc.VendorId;
        info.device_id = desc.DeviceId;
        info.dedicated_video_memory_bytes =
            static_cast<std::uint64_t>(desc.DedicatedVideoMemory);
        info.shared_system_memory_bytes =
            static_cast<std::uint64_t>(desc.SharedSystemMemory);
        bool duplicate = false;
        for (const GpuAdapterInfo& existing : adapters) {
            if (existing.name == info.name &&
                existing.vendor_id == info.vendor_id &&
                existing.device_id == info.device_id &&
                existing.dedicated_video_memory_bytes ==
                    info.dedicated_video_memory_bytes &&
                existing.shared_system_memory_bytes ==
                    info.shared_system_memory_bytes) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        adapters.push_back(std::move(info));
    }
    factory->Release();
    return true;
#elif defined(__linux__)
    const std::filesystem::path drm("/sys/class/drm");
    std::error_code ec;
    if (!std::filesystem::exists(drm, ec)) return true;
    for (const auto& entry : std::filesystem::directory_iterator(drm, ec)) {
        if (ec) {
            error = "cannot enumerate /sys/class/drm";
            return false;
        }
        const std::string name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 ||
            name.find('-') != std::string::npos) {
            continue;
        }
        std::ifstream vram(entry.path() / "device" / "mem_info_vram_total");
        std::string line;
        if (!std::getline(vram, line)) continue;
        std::uint64_t bytes = 0;
        if (!parseU64(line.c_str(), bytes)) continue;
        GpuAdapterInfo info;
        info.name = name;
        (void)readHexId(entry.path() / "device" / "vendor", info.vendor_id);
        (void)readHexId(entry.path() / "device" / "device", info.device_id);
        info.dedicated_video_memory_bytes = bytes;
        adapters.push_back(std::move(info));
    }
    return true;
#else
    error = "GPU probe unsupported on this platform";
    return false;
#endif
}

void usage(std::ostream& out) {
    out << "usage: captraw_resource_probe [--gpu-shared BYTES] "
           "[--electron-rss BYTES] [--reserve BYTES] "
           "[--electron-rss-pid PID]... "
           "[--electron-process-tree ROOT_PID]... "
           "[--electron-process-name NAME]... "
           "[--gpu-probe] "
           "[--high-percent 1..100] [--low-percent 1..100] [--json]\n"
           "       captraw_resource_probe --help\n"
           "Physical total/available memory is probed from the OS. GPU shared "
           "memory and Electron RSS are explicit inputs (default 0); no GPU "
           "or automatic process-tree discovery is attempted. Each "
           "repeatable --electron-rss-pid measures one process; each "
           "--electron-process-tree measures its root plus descendants "
           "(deduplicated within trees); --electron-process-name matches "
           "Windows exe names (case-insensitive) or Linux comm names. "
           "All add to --electron-rss. Percent defaults are 80/60.\n";
    out << "       --gpu-probe reports raw adapter capacities without changing "
           "--gpu-shared (Windows DXGI non-software adapters; Linux "
           "/sys/class/drm vram_total, best effort).\n";
}

bool parseU64(const char* text, std::uint64_t& value) {
    if (text == nullptr || text[0] == '\0') return false;
    const std::size_t size = std::strlen(text);
    const auto parsed = std::from_chars(text, text + size, value, 10);
    return parsed.ec == std::errc() && parsed.ptr == text + size;
}

bool parsePercent(const char* text, std::uint8_t& value) {
    std::uint64_t parsed = 0;
    if (!parseU64(text, parsed) || parsed > 100u) return false;
    value = static_cast<std::uint8_t>(parsed);
    return true;
}

void writeJsonString(std::ostream& out, std::string_view text) {
    out << '"';
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') out << '\\';
        out << static_cast<char>(c);
    }
    out << '"';
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t gpuShared = 0;
    std::uint64_t electronRss = 0;
    std::vector<std::uint64_t> electronRssPids;
    std::vector<std::uint64_t> electronTreeRoots;
    std::vector<std::string> electronNames;
    bool gpuProbe = false;
    std::uint64_t reserve = 0;
    std::uint8_t highPercent = 80;
    std::uint8_t lowPercent = 60;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            usage(std::cout);
            return 0;
        }
        if (arg == "--json") {
            json = true;
            continue;
        }
        if (arg == "--gpu-probe") {
            gpuProbe = true;
            continue;
        }
        if (arg == "--high-percent" || arg == "--low-percent") {
            if (i + 1 >= argc) {
                usage(std::cerr);
                return 2;
            }
            const char* value = argv[++i];
            const bool ok = arg == "--high-percent"
                                ? parsePercent(value, highPercent)
                                : parsePercent(value, lowPercent);
            if (!ok) {
                std::cerr << "captraw_resource_probe: invalid percentage\n";
                return 2;
            }
            continue;
        }
        if (arg == "--gpu-shared" || arg == "--electron-rss" ||
            arg == "--reserve") {
            if (i + 1 >= argc) {
                usage(std::cerr);
                return 2;
            }
            std::uint64_t value = 0;
            if (!parseU64(argv[++i], value)) {
                std::cerr << "captraw_resource_probe: invalid byte value\n";
                return 2;
            }
            if (arg == "--gpu-shared") gpuShared = value;
            else if (arg == "--electron-rss") electronRss = value;
            else reserve = value;
            continue;
        }
        if (arg == "--electron-rss-pid") {
            if (i + 1 >= argc) {
                usage(std::cerr);
                return 2;
            }
            std::uint64_t pid = 0;
            if (!parseU64(argv[++i], pid) || pid == 0 ||
                pid > 0xFFFFFFFFULL) {
                std::cerr << "captraw_resource_probe: invalid PID\n";
                return 2;
            }
            electronRssPids.push_back(pid);
            continue;
        }
        if (arg == "--electron-process-tree") {
            if (i + 1 >= argc) {
                usage(std::cerr);
                return 2;
            }
            std::uint64_t pid = 0;
            if (!parseU64(argv[++i], pid) || pid == 0 ||
                pid > 0xFFFFFFFFULL) {
                std::cerr << "captraw_resource_probe: invalid process tree root PID\n";
                return 2;
            }
            electronTreeRoots.push_back(pid);
            continue;
        }
        if (arg == "--electron-process-name") {
            if (i + 1 >= argc) {
                usage(std::cerr);
                return 2;
            }
            const char* value = argv[++i];
            if (value == nullptr || value[0] == '\0' ||
                std::strlen(value) > 128u) {
                std::cerr << "captraw_resource_probe: invalid process name\n";
                return 2;
            }
            electronNames.emplace_back(value);
            continue;
        }
        usage(std::cerr);
        return 2;
    }

    const MemorySnapshot memory = probeMemory();
    if (!memory.ok) {
        std::cerr << "captraw_resource_probe: physical memory probe unavailable\n";
        return 3;
    }
    std::vector<MeasuredRss> measured;
    std::uint64_t measuredTotal = 0;
    std::vector<std::uint64_t> measuredPidOrder;
    for (const std::uint64_t pid : electronRssPids) {
        std::uint64_t rss = 0;
        if (!probeProcessRss(pid, rss)) {
            std::cerr << "captraw_resource_probe: cannot read RSS for PID "
                      << pid << "\n";
            return 4;
        }
        measured.push_back(MeasuredRss{pid, rss});
        measuredPidOrder.push_back(pid);
        measuredTotal = satAdd(measuredTotal, rss);
    }
    for (const std::uint64_t root : electronTreeRoots) {
        std::vector<std::uint64_t> treePids;
        if (!collectProcessTree(root, treePids)) {
            std::cerr << "captraw_resource_probe: cannot enumerate process tree "
                      << root << "\n";
            return 4;
        }
        for (const std::uint64_t pid : treePids) {
            if (std::find(measuredPidOrder.begin(), measuredPidOrder.end(),
                          pid) != measuredPidOrder.end()) {
                continue;
            }
            std::uint64_t rss = 0;
            if (!probeProcessRss(pid, rss)) {
                std::cerr << "captraw_resource_probe: cannot read RSS for tree PID "
                          << pid << "\n";
                return 4;
            }
            measured.push_back(MeasuredRss{pid, rss});
            measuredPidOrder.push_back(pid);
            measuredTotal = satAdd(measuredTotal, rss);
        }
    }
    for (const std::string& name : electronNames) {
        std::vector<std::uint64_t> matched;
        if (!collectProcessesByName(name, matched)) {
            std::cerr << "captraw_resource_probe: cannot enumerate processes "
                         "by name " << name << "\n";
            return 4;
        }
        for (const std::uint64_t pid : matched) {
            if (std::find(measuredPidOrder.begin(), measuredPidOrder.end(),
                          pid) != measuredPidOrder.end()) {
                continue;
            }
            std::uint64_t rss = 0;
            if (!probeProcessRss(pid, rss)) {
                // A matching process may exit between enumeration and read;
                // skip transient exits here rather than failing the snapshot.
                continue;
            }
            measured.push_back(MeasuredRss{pid, rss});
            measuredPidOrder.push_back(pid);
            measuredTotal = satAdd(measuredTotal, rss);
        }
    }
    electronRss = satAdd(electronRss, measuredTotal);
    captraw::core::BudgetInput input;
    input.physical_total_bytes = memory.total_bytes;
    input.physical_available_bytes = memory.available_bytes;
    input.gpu_shared_bytes = gpuShared;
    input.electron_rss_bytes = electronRss;
    input.safety_reserve_bytes = reserve;
    input.high_watermark_percent = highPercent;
    input.low_watermark_percent = lowPercent;
    captraw::core::BudgetPlan plan;
    if (captraw::core::planMemoryBudget(input, plan) !=
        captraw::core::BudgetStatus::Ok) {
        std::cerr << "captraw_resource_probe: invalid budget inputs\n";
        return 1;
    }
    std::vector<GpuAdapterInfo> gpuAdapters;
    std::string gpuError;
    bool gpuProbeOk = true;
    if (gpuProbe) {
        gpuProbeOk = probeGpuAdapters(gpuAdapters, gpuError);
    }
    if (json) {
        std::cout << "{\"platform\":\"" << memory.platform
                  << "\",\"physicalTotalBytes\":" << memory.total_bytes
                  << ",\"physicalAvailableBytes\":" << memory.available_bytes
                  << ",\"gpuSharedBytes\":" << gpuShared
                  << ",\"electronRssBytes\":" << electronRss
                  << ",\"measuredElectronRssBytes\":" << measuredTotal
                  << ",\"electronRssPids\":[";
        for (std::size_t index = 0; index < measured.size(); ++index) {
            if (index != 0u) std::cout << ',';
            std::cout << "{\"pid\":" << measured[index].pid
                      << ",\"rssBytes\":" << measured[index].rss_bytes << "}";
        }
        std::cout << "]"
                  << ",\"electronProcessTreeRootPids\":[";
        for (std::size_t index = 0; index < electronTreeRoots.size(); ++index) {
            if (index != 0u) std::cout << ',';
            std::cout << electronTreeRoots[index];
        }
        std::cout << "]"
                  << ",\"electronProcessNameQueries\":[";
        for (std::size_t index = 0; index < electronNames.size(); ++index) {
            if (index != 0u) std::cout << ',';
            std::cout << "\"" ;
            for (const unsigned char c : electronNames[index]) {
                if (c == '"' || c == '\\') std::cout << '\\';
                std::cout << static_cast<char>(c);
            }
            std::cout << "\"";
        }
        std::cout << "]"
                  << ",\"safetyReserveBytes\":" << reserve
                  << ",\"highWatermarkPercent\":" << +highPercent
                  << ",\"lowWatermarkPercent\":" << +lowPercent
                  << ",\"plan\":{\"usableBytes\":" << plan.usable_bytes
                  << ",\"reservedBytes\":" << plan.reserved_bytes
                  << ",\"budgetBytes\":" << plan.budget_bytes
                  << ",\"highWatermarkBytes\":" << plan.high_watermark_bytes
                  << ",\"lowWatermarkBytes\":" << plan.low_watermark_bytes
                  << "},\"status\":\"Ok\"";
        if (gpuProbe) {
            std::cout << ",\"gpuProbeOk\":" << (gpuProbeOk ? "true" : "false")
                      << ",\"gpuProbeError\":";
            writeJsonString(std::cout, gpuError);
            std::cout << ",\"gpuAdapters\":[";
            for (std::size_t index = 0; index < gpuAdapters.size(); ++index) {
                if (index != 0u) std::cout << ',';
                const GpuAdapterInfo& adapter = gpuAdapters[index];
                std::cout << "{\"name\":";
                writeJsonString(std::cout, adapter.name);
                std::cout << ",\"vendorId\":" << adapter.vendor_id
                          << ",\"deviceId\":" << adapter.device_id
                          << ",\"dedicatedVideoMemoryBytes\":"
                          << adapter.dedicated_video_memory_bytes
                          << ",\"sharedSystemMemoryBytes\":"
                          << adapter.shared_system_memory_bytes << "}";
            }
            std::cout << "]";
        }
        std::cout << "}\n";
    } else {
        std::cout << "platform=" << memory.platform << "\n"
                  << "physicalTotalBytes=" << memory.total_bytes << "\n"
                  << "physicalAvailableBytes=" << memory.available_bytes << "\n"
                  << "gpuSharedBytes=" << gpuShared
                  << " electronRssBytes=" << electronRss
                  << " measuredElectronRssBytes=" << measuredTotal
                  << " measuredPidCount=" << measured.size()
                  << " safetyReserveBytes=" << reserve << "\n"
                  << "highPercent=" << +highPercent
                  << " lowPercent=" << +lowPercent << "\n"
                  << "usableBytes=" << plan.usable_bytes
                  << " reservedBytes=" << plan.reserved_bytes << "\n"
                  << "budgetBytes=" << plan.budget_bytes
                  << " highWatermarkBytes=" << plan.high_watermark_bytes
                  << " lowWatermarkBytes=" << plan.low_watermark_bytes << "\n"
                  << "status=Ok\n";
        if (gpuProbe) {
            std::cout << "gpuProbeOk=" << (gpuProbeOk ? "true" : "false")
                      << " gpuAdapterCount=" << gpuAdapters.size() << "\n";
            if (!gpuError.empty()) {
                std::cout << "gpuProbeError=" << gpuError << "\n";
            }
            for (const GpuAdapterInfo& adapter : gpuAdapters) {
                std::cout << "gpuAdapterName=" << adapter.name
                          << " vendorId=" << adapter.vendor_id
                          << " deviceId=" << adapter.device_id
                          << " dedicatedVideoMemoryBytes="
                          << adapter.dedicated_video_memory_bytes
                          << " sharedSystemMemoryBytes="
                          << adapter.shared_system_memory_bytes << "\n";
            }
        }
    }
    return 0;
}
