#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <TlHelp32.h>
#include <Psapi.h>
#include <winternl.h>
#include <stackwell/plugin_api.h>

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "Psapi.lib")

namespace
{
    const StackwellHostApi* g_host = nullptr;
    std::string g_snapshot;

    void log(const std::string& value)
    {
        if (g_host && g_host->log_info) g_host->log_info(value.c_str());
    }

    struct ProcessSample
    {
        ULONGLONG cpu_time_100ns = 0;
        ULONGLONG sampled_at_ms = 0;
    };

    struct ProcessInfo
    {
        DWORD pid = 0;
        std::wstring name;
        ULONGLONG working_set = 0;
        double cpu_percent = 0.0;
    };

    std::unordered_map<DWORD, ProcessSample> g_process_samples;
    ULONGLONG g_last_idle = 0;
    ULONGLONG g_last_kernel = 0;
    ULONGLONG g_last_user = 0;
    bool g_has_cpu_sample = false;
    double g_cpu_percent = 0.0;
    enum class ProcessSort { Name, Cpu, Memory, Pid };
    ProcessSort g_process_sort = ProcessSort::Memory;

    ULONGLONG filetime_value(const FILETIME& value)
    {
        ULARGE_INTEGER result{};
        result.LowPart = value.dwLowDateTime;
        result.HighPart = value.dwHighDateTime;
        return result.QuadPart;
    }

    std::string wide_to_utf8(const std::wstring& value)
    {
        if (value.empty()) return {};
        const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(),
            static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
        if (length <= 0) return "unknown";
        std::string result(static_cast<std::size_t>(length), '\0');
        WideCharToMultiByte(CP_UTF8, 0, value.data(),
            static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
        return result;
    }

    std::string bytes_to_text(ULONGLONG bytes)
    {
        std::ostringstream out;
        out << std::fixed << std::setprecision(1)
            << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << " GiB";
        return out.str();
    }

    std::string uptime_to_text(ULONGLONG milliseconds)
    {
        const ULONGLONG total_minutes = milliseconds / 60000;
        const ULONGLONG days = total_minutes / 1440;
        const ULONGLONG hours = (total_minutes % 1440) / 60;
        const ULONGLONG minutes = total_minutes % 60;
        std::ostringstream out;
        if (days) out << days << "d ";
        out << hours << "h " << minutes << "m";
        return out.str();
    }

    void update_total_cpu()
    {
        FILETIME idle{}, kernel{}, user{};
        if (!GetSystemTimes(&idle, &kernel, &user)) return;

        const ULONGLONG idle_now = filetime_value(idle);
        const ULONGLONG kernel_now = filetime_value(kernel);
        const ULONGLONG user_now = filetime_value(user);

        if (g_has_cpu_sample)
        {
            const ULONGLONG idle_delta = idle_now - g_last_idle;
            const ULONGLONG total_delta =
                (kernel_now - g_last_kernel) + (user_now - g_last_user);
            if (total_delta > 0 && idle_delta <= total_delta)
            {
                g_cpu_percent = 100.0 *
                    static_cast<double>(total_delta - idle_delta) /
                    static_cast<double>(total_delta);
            }
        }

        g_last_idle = idle_now;
        g_last_kernel = kernel_now;
        g_last_user = user_now;
        g_has_cpu_sample = true;
    }

    std::vector<ProcessInfo> collect_processes()
    {
        std::vector<ProcessInfo> processes;
        std::unordered_map<DWORD, ProcessSample> current_samples;
        const ULONGLONG now = GetTickCount64();
        const DWORD processor_count = std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return processes;

        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);

        if (Process32FirstW(snapshot, &entry))
        {
            do
            {
                ProcessInfo item;
                item.pid = entry.th32ProcessID;
                item.name = entry.szExeFile;

                HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                    FALSE, item.pid);
                if (process)
                {
                    FILETIME created{}, exited{}, kernel{}, user{};
                    if (GetProcessTimes(process, &created, &exited, &kernel, &user))
                    {
                        const ULONGLONG cpu_time =
                            filetime_value(kernel) + filetime_value(user);
                        current_samples[item.pid] = {cpu_time, now};

                        const auto previous = g_process_samples.find(item.pid);
                        if (previous != g_process_samples.end() &&
                            now > previous->second.sampled_at_ms &&
                            cpu_time >= previous->second.cpu_time_100ns)
                        {
                            const ULONGLONG elapsed_ms = now - previous->second.sampled_at_ms;
                            const ULONGLONG cpu_delta = cpu_time - previous->second.cpu_time_100ns;
                            const double denominator =
                                static_cast<double>(elapsed_ms) * 10000.0 * processor_count;
                            if (denominator > 0.0)
                                item.cpu_percent = std::min(100.0,
                                    100.0 * static_cast<double>(cpu_delta) / denominator);
                        }
                    }

                    PROCESS_MEMORY_COUNTERS_EX counters{};
                    counters.cb = sizeof(counters);
                    if (GetProcessMemoryInfo(process,
                        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                        sizeof(counters)))
                    {
                        item.working_set = counters.WorkingSetSize;
                    }
                    CloseHandle(process);
                }

                processes.push_back(std::move(item));
            } while (Process32NextW(snapshot, &entry));
        }

        CloseHandle(snapshot);
        g_process_samples.swap(current_samples);

        std::sort(processes.begin(), processes.end(),
            [](const ProcessInfo& left, const ProcessInfo& right)
            {
                switch (g_process_sort)
                {
                    case ProcessSort::Name:
                        return _wcsicmp(left.name.c_str(), right.name.c_str()) < 0;
                    case ProcessSort::Cpu:
                        return left.cpu_percent > right.cpu_percent;
                    case ProcessSort::Pid:
                        return left.pid < right.pid;
                    case ProcessSort::Memory:
                    default:
                        return left.working_set > right.working_set;
                }
            });
        return processes;
    }

    const char* STACKWELL_PLUGIN_CALL get_diagnostics_content()
    {
        SYSTEM_INFO system{};
        GetNativeSystemInfo(&system);

        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        const bool memory_ok = GlobalMemoryStatusEx(&memory) != FALSE;

        using RtlGetVersionFn = LONG (WINAPI*)(PRTL_OSVERSIONINFOW);
        auto ntdll = GetModuleHandleW(L"ntdll.dll");
        auto rtl_get_version = reinterpret_cast<RtlGetVersionFn>(
            ntdll ? GetProcAddress(ntdll, "RtlGetVersion") : nullptr);
        RTL_OSVERSIONINFOW version{};
        version.dwOSVersionInfoSize = sizeof(version);
        const bool version_ok = rtl_get_version && rtl_get_version(&version) == 0;

        update_total_cpu();
        const auto processes = collect_processes();

        std::ostringstream out;
        out << "SYSTEM  ";
        if (version_ok)
        {
            const char* product_name = "Windows";
            if (version.dwMajorVersion == 10 && version.dwMinorVersion == 0)
                product_name = version.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 3)
                product_name = "Windows 8.1";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 2)
                product_name = "Windows 8";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 1)
                product_name = "Windows 7";
            out << product_name << " | build " << version.dwBuildNumber;
        }
        else out << "Version unavailable";
        out << " | uptime " << uptime_to_text(GetTickCount64()) << "\n";

        out << "CPU  " << std::fixed << std::setprecision(1) << g_cpu_percent
            << "% | " << system.dwNumberOfProcessors << " logical processors | ";
        switch (system.wProcessorArchitecture)
        {
            case PROCESSOR_ARCHITECTURE_AMD64: out << "x64"; break;
            case PROCESSOR_ARCHITECTURE_ARM64: out << "ARM64"; break;
            case PROCESSOR_ARCHITECTURE_INTEL: out << "x86"; break;
            default: out << "Unknown architecture"; break;
        }
        out << "\n";

        out << "RAM  ";
        if (memory_ok)
        {
            out << bytes_to_text(memory.ullTotalPhys - memory.ullAvailPhys)
                << " / " << bytes_to_text(memory.ullTotalPhys)
                << " (" << memory.dwMemoryLoad << "% used)"
                << " | " << bytes_to_text(memory.ullAvailPhys) << " available";
        }
        else out << "Unavailable";
        out << "\n";

        const char* sort_name = "Memory";
        switch (g_process_sort)
        {
            case ProcessSort::Name: sort_name = "Name"; break;
            case ProcessSort::Cpu: sort_name = "CPU"; break;
            case ProcessSort::Pid: sort_name = "PID"; break;
            case ProcessSort::Memory: break;
        }
        out << "PROCESSES  " << processes.size() << " running | sorted by " << sort_name << "\n";
        out << "PROCESS NAME\tPID\tCPU %\tRAM MB\n";

        for (std::size_t i = 0; i < processes.size(); ++i)
        {
            const auto& process = processes[i];
            out << wide_to_utf8(process.name) << "\t"
                << process.pid << "\t"
                << std::fixed << std::setprecision(1) << process.cpu_percent << "\t"
                << (static_cast<double>(process.working_set) / (1024.0 * 1024.0))
                << "\n";
        }

        out << "STORAGE  fixed drives\n";
        const DWORD drive_mask = GetLogicalDrives();
        unsigned shown_drives = 0;
        for (wchar_t letter = L'A'; letter <= L'Z' && shown_drives < 3; ++letter)
        {
            if (!(drive_mask & (1u << (letter - L'A')))) continue;
            wchar_t root[] = {letter, L':', L'\\', L'\0'};
            if (GetDriveTypeW(root) != DRIVE_FIXED) continue;

            ULARGE_INTEGER available{}, total{}, free{};
            if (GetDiskFreeSpaceExW(root, &available, &total, &free))
            {
                out << static_cast<char>(letter) << ": "
                    << bytes_to_text(total.QuadPart) << " total, "
                    << bytes_to_text(available.QuadPart) << " free\n";
                ++shown_drives;
            }
        }
        if (shown_drives == 0) out << "No fixed drive information available\n";

        out << "Note: CPU values update every second; process access may be restricted.";
        g_snapshot = out.str();
        return g_snapshot.c_str();
    }

    void STACKWELL_PLUGIN_CALL on_page_action(const char* action_id)
    {
        if (!action_id) return;
        if (strcmp(action_id, "sort-name") == 0) g_process_sort = ProcessSort::Name;
        else if (strcmp(action_id, "sort-cpu") == 0) g_process_sort = ProcessSort::Cpu;
        else if (strcmp(action_id, "sort-memory") == 0) g_process_sort = ProcessSort::Memory;
        else if (strcmp(action_id, "sort-pid") == 0) g_process_sort = ProcessSort::Pid;
    }

    int STACKWELL_PLUGIN_CALL initialize(const StackwellHostApi* host)
    {
        if (!host || host->api_version < 2 ||
            host->struct_size < sizeof(StackwellHostApi) ||
            !host->register_page) return 1;
        g_host = host;
        static const StackwellPluginPageAction actions[] = {
            {"sort-name", "Name"},
            {"sort-cpu", "CPU"},
            {"sort-memory", "Memory"},
            {"sort-pid", "PID"}
        };
        static const StackwellPluginPage page{
            sizeof(StackwellPluginPage), "system-overview",
            "System Diagnostics", get_diagnostics_content,
            actions, static_cast<uint32_t>(sizeof(actions) / sizeof(actions[0])),
            on_page_action
        };
        if (host->register_page(host->host_context, &page) != 0)
        {
            g_host = nullptr;
            return 2;
        }
        log("Diagnostics page registered.");
        return 0;
    }

    void STACKWELL_PLUGIN_CALL shutdown()
    {
        log("Diagnostics plugin stopped.");
        g_host = nullptr;
        g_snapshot.clear();
        g_process_samples.clear();
        g_has_cpu_sample = false;
    }

    const StackwellPluginDescriptor DESCRIPTOR{
        sizeof(StackwellPluginDescriptor), STACKWELL_PLUGIN_API_VERSION,
        "Diagnostics", "0.4.0", initialize, shutdown,
        "NULL.WORKSPACE",
        "Displays live system load and a sortable full process list.",
        "0.1.0"
    };
}

extern "C" STACKWELL_PLUGIN_EXPORT
const StackwellPluginDescriptor*
STACKWELL_PLUGIN_CALL stackwell_plugin_query(void)
{
    return &DESCRIPTOR;
}
