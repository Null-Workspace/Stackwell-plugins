#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <TlHelp32.h>
#include <Psapi.h>
#include <Shellapi.h>
#include <winternl.h>
#include <stackwell/plugin_api.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "Psapi.lib")
#pragma comment(lib, "Shell32.lib")

namespace
{
    const StackwellHostApi* g_host = nullptr;
    std::string g_snapshot;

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
    DWORD g_selected_pid = 0;
    std::wstring g_selected_name;

    enum class ProcessSort { Name, Cpu, Memory, Pid };
    ProcessSort g_process_sort = ProcessSort::Memory;

    void log_info(const std::string& value)
    {
        if (g_host && g_host->log_info)
            g_host->log_info(value.c_str());
    }

    void log_error(const std::string& value)
    {
        if (g_host && g_host->log_error)
            g_host->log_error(value.c_str());
    }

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

    std::wstring utf8_to_wide(const std::string& value)
    {
        if (value.empty()) return {};
        const int length = MultiByteToWideChar(CP_UTF8, 0, value.data(),
            static_cast<int>(value.size()), nullptr, 0);
        if (length <= 0) return {};
        std::wstring result(static_cast<std::size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, value.data(),
            static_cast<int>(value.size()), result.data(), length);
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

        if (g_has_cpu_sample &&
            idle_now >= g_last_idle &&
            kernel_now >= g_last_kernel &&
            user_now >= g_last_user)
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
        const DWORD processor_count =
            std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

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

                HANDLE process = OpenProcess(
                    PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                    FALSE,
                    item.pid
                );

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
                            const ULONGLONG elapsed_ms =
                                now - previous->second.sampled_at_ms;
                            const ULONGLONG cpu_delta =
                                cpu_time - previous->second.cpu_time_100ns;
                            const double denominator =
                                static_cast<double>(elapsed_ms) * 10000.0 *
                                processor_count;
                            if (denominator > 0.0)
                            {
                                item.cpu_percent = std::min(
                                    100.0,
                                    100.0 * static_cast<double>(cpu_delta) /
                                        denominator
                                );
                            }
                        }
                    }

                    PROCESS_MEMORY_COUNTERS_EX counters{};
                    counters.cb = sizeof(counters);
                    if (GetProcessMemoryInfo(
                        process,
                        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                        sizeof(counters)))
                    {
                        item.working_set = counters.WorkingSetSize;
                    }

                    CloseHandle(process);
                }

                if (item.pid == g_selected_pid)
                    g_selected_name = item.name;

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

        if (g_selected_pid != 0 &&
            std::none_of(processes.begin(), processes.end(),
                [](const ProcessInfo& item) { return item.pid == g_selected_pid; }))
        {
            g_selected_pid = 0;
            g_selected_name.clear();
        }

        return processes;
    }

    bool is_protected_process(DWORD pid, const std::wstring& name, HANDLE process)
    {
        if (pid == 0 || pid == 4 || pid == GetCurrentProcessId())
            return true;

        static const wchar_t* protected_names[] = {
            L"csrss.exe", L"wininit.exe", L"services.exe",
            L"lsass.exe", L"smss.exe", L"winlogon.exe",
            L"system", L"registry", L"secure system"
        };

        for (const auto* protected_name : protected_names)
        {
            if (_wcsicmp(name.c_str(), protected_name) == 0)
                return true;
        }

        using IsProcessCriticalFn = BOOL (WINAPI*)(HANDLE, PBOOL);
        const auto kernel = GetModuleHandleW(L"kernel32.dll");
        const auto is_critical = reinterpret_cast<IsProcessCriticalFn>(
            kernel ? GetProcAddress(kernel, "IsProcessCritical") : nullptr);

        BOOL critical = FALSE;
        return is_critical && is_critical(process, &critical) && critical;
    }

    bool get_process_path(DWORD pid, std::wstring& path)
    {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) return false;

        std::vector<wchar_t> buffer(32768);
        DWORD length = static_cast<DWORD>(buffer.size());
        const BOOL ok = QueryFullProcessImageNameW(
            process, 0, buffer.data(), &length);
        CloseHandle(process);

        if (!ok) return false;
        path.assign(buffer.data(), length);
        return true;
    }

    void end_selected_process()
    {
        if (g_selected_pid == 0)
        {
            MessageBoxW(nullptr, L"Select a process first.",
                L"Stackwell Diagnostics", MB_ICONINFORMATION | MB_OK);
            return;
        }

        const DWORD pid = g_selected_pid;
        HANDLE process = OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
            FALSE,
            pid
        );

        if (!process)
        {
            log_error("Unable to open selected process for termination. Windows denied access or it exited.");
            MessageBoxW(nullptr,
                L"Windows could not open this process. It may have exited or access may be restricted.",
                L"Stackwell Diagnostics", MB_ICONWARNING | MB_OK);
            return;
        }

        std::wstring name = g_selected_name.empty() ? L"Process" : g_selected_name;
        std::wstring path;
        if (get_process_path(pid, path))
        {
            const auto separator = path.find_last_of(L"\\/");
            name = separator == std::wstring::npos ? path : path.substr(separator + 1);
        }

        if (is_protected_process(pid, name, process))
        {
            CloseHandle(process);
            MessageBoxW(nullptr,
                L"Stackwell blocked this operation because the selected process is protected or critical.",
                L"Stackwell Diagnostics", MB_ICONWARNING | MB_OK);
            return;
        }

        const std::wstring prompt =
            L"End the selected process?\n\n" + name +
            L"\nPID: " + std::to_wstring(pid) +
            L"\n\nUnsaved work in this process may be lost.";

        const int answer = MessageBoxW(
            nullptr, prompt.c_str(), L"End task",
            MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2
        );

        if (answer != IDYES)
        {
            CloseHandle(process);
            return;
        }

        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT)
        {
            if (TerminateProcess(process, 1))
            {
                log_info("End task requested for PID " + std::to_string(pid));
                g_selected_pid = 0;
                g_selected_name.clear();
            }
            else
            {
                log_error("Windows refused to terminate PID " + std::to_string(pid) +
                    " (error " + std::to_string(GetLastError()) + ")");
                MessageBoxW(nullptr,
                    L"Windows could not end this process. Access may be restricted.",
                    L"Stackwell Diagnostics", MB_ICONERROR | MB_OK);
            }
        }

        CloseHandle(process);
    }

    void open_selected_location(bool properties)
    {
        if (g_selected_pid == 0)
        {
            MessageBoxW(nullptr, L"Select a process first.",
                L"Stackwell Diagnostics", MB_ICONINFORMATION | MB_OK);
            return;
        }

        std::wstring path;
        if (!get_process_path(g_selected_pid, path))
        {
            MessageBoxW(nullptr,
                L"The executable path is unavailable. Windows may restrict access to this process.",
                L"Stackwell Diagnostics", MB_ICONWARNING | MB_OK);
            return;
        }

        if (properties)
        {
            ShellExecuteW(nullptr, L"properties", path.c_str(),
                nullptr, nullptr, SW_SHOWNORMAL);
        }
        else
        {
            const std::wstring arguments = L"/select,\"" + path + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe",
                arguments.c_str(), nullptr, SW_SHOWNORMAL);
        }
    }

    const char* STACKWELL_PLUGIN_CALL get_diagnostics_content()
    {
        SYSTEM_INFO system{};
        GetNativeSystemInfo(&system);

        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        const bool memory_ok = GlobalMemoryStatusEx(&memory) != FALSE;

        using RtlGetVersionFn = LONG (WINAPI*)(PRTL_OSVERSIONINFOW);
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto rtl_get_version = reinterpret_cast<RtlGetVersionFn>(
            ntdll ? GetProcAddress(ntdll, "RtlGetVersion") : nullptr);

        RTL_OSVERSIONINFOW version{};
        version.dwOSVersionInfoSize = sizeof(version);
        const bool version_ok = rtl_get_version && rtl_get_version(&version) == 0;

        update_total_cpu();
        const auto processes = collect_processes();

        std::ostringstream out;
        out << "SYSTEM\t";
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
        out << "\tUptime\t" << uptime_to_text(GetTickCount64()) << "\n";

        out << "CPU\t" << std::fixed << std::setprecision(1) << g_cpu_percent
            << "%\tLogical processors\t" << system.dwNumberOfProcessors << "\n";

        out << "RAM\t";
        if (memory_ok)
        {
            out << bytes_to_text(memory.ullTotalPhys - memory.ullAvailPhys)
                << " / " << bytes_to_text(memory.ullTotalPhys)
                << "\tUsage\t" << memory.dwMemoryLoad << "%";
        }
        else out << "Unavailable\tUsage\tUnavailable";
        out << "\n\n";

        out << "PROCESSES\t" << processes.size()
            << "\tSelected PID\t" << (g_selected_pid ? std::to_string(g_selected_pid) : "None") << "\n";
        out << "PROCESS NAME\tPID\tCPU %\tRAM MB\n";

        for (const auto& process : processes)
        {
            const bool selected = process.pid == g_selected_pid;
            out << "@PROC@" << (selected ? "> " : "  ")
                << wide_to_utf8(process.name) << "\t"
                << process.pid << "\t"
                << std::fixed << std::setprecision(1) << process.cpu_percent << "\t"
                << (static_cast<double>(process.working_set) / (1024.0 * 1024.0))
                << "\n";
        }

        out << "\nSelect a process row, then choose an action above.\n";
        out << "CPU and memory values are sampled once per second. Some system processes restrict access.";
        g_snapshot = out.str();
        return g_snapshot.c_str();
    }

    void STACKWELL_PLUGIN_CALL on_page_action(const char* action_id)
    {
        if (!action_id) return;

        const std::string action(action_id);
        constexpr const char* selection_prefix = "select-process:";
        if (action.rfind(selection_prefix, 0) == 0)
        {
            DWORD pid = 0;
            const char* first = action.data() + std::strlen(selection_prefix);
            const char* last = action.data() + action.size();
            const auto parsed = std::from_chars(first, last, pid);
            if (parsed.ec == std::errc{} && parsed.ptr == last)
            {
                g_selected_pid = pid;
                g_selected_name.clear();
            }
            return;
        }

        if (action == "refresh")
        {
            g_has_cpu_sample = false;
            g_process_samples.clear();
        }
        else if (action == "end-task") end_selected_process();
        else if (action == "open-location") open_selected_location(false);
        else if (action == "properties") open_selected_location(true);
        else if (action == "sort-name") g_process_sort = ProcessSort::Name;
        else if (action == "sort-cpu") g_process_sort = ProcessSort::Cpu;
        else if (action == "sort-memory") g_process_sort = ProcessSort::Memory;
        else if (action == "sort-pid") g_process_sort = ProcessSort::Pid;
    }

    int STACKWELL_PLUGIN_CALL initialize(const StackwellHostApi* host)
    {
        if (!host || host->api_version < 3 ||
            host->struct_size < sizeof(StackwellHostApi) ||
            !host->register_page)
            return 1;

        g_host = host;
        static const StackwellPluginPageAction actions[] = {
            {"refresh", "Refresh"},
            {"end-task", "End task"},
            {"open-location", "Open folder"},
            {"properties", "Properties"},
            {"sort-name", "Name"},
            {"sort-cpu", "CPU"},
            {"sort-memory", "Memory"},
            {"sort-pid", "PID"}
        };

        static const StackwellPluginPage page{
            sizeof(StackwellPluginPage),
            "system-overview",
            "System Diagnostics",
            get_diagnostics_content,
            actions,
            static_cast<uint32_t>(sizeof(actions) / sizeof(actions[0])),
            on_page_action
        };

        if (host->register_page(host->host_context, &page) != 0)
        {
            g_host = nullptr;
            return 2;
        }

        log_info("Diagnostics page registered with process management actions.");
        return 0;
    }

    void STACKWELL_PLUGIN_CALL shutdown()
    {
        log_info("Diagnostics plugin stopped.");
        g_host = nullptr;
        g_snapshot.clear();
        g_process_samples.clear();
        g_has_cpu_sample = false;
        g_selected_pid = 0;
        g_selected_name.clear();
    }

    const StackwellPluginDescriptor DESCRIPTOR{
        sizeof(StackwellPluginDescriptor),
        STACKWELL_PLUGIN_API_VERSION,
        "Diagnostics",
        "0.5.0",
        initialize,
        shutdown,
        "NULL.WORKSPACE",
        "Live system overview, sortable process list and guarded process actions.",
        "0.1.0"
    };
}

extern "C" STACKWELL_PLUGIN_EXPORT
const StackwellPluginDescriptor*
STACKWELL_PLUGIN_CALL stackwell_plugin_query(void)
{
    return &DESCRIPTOR;
}