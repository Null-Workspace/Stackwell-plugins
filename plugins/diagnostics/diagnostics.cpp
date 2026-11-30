#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <winternl.h>
#include <stackwell/plugin_api.h>

#include <iomanip>
#include <sstream>
#include <string>

namespace
{
    const StackwellHostApi* g_host = nullptr;
    std::string g_snapshot;

    void log(const std::string& value)
    {
        if (g_host && g_host->log_info) g_host->log_info(value.c_str());
    }

    std::string bytes_to_text(ULONGLONG bytes)
    {
        std::ostringstream out;
        out << std::fixed << std::setprecision(2)
            << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << " GiB";
        return out.str();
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

        std::ostringstream out;
        out << "OPERATING SYSTEM\n";
        if (version_ok)
        {
            // Windows 11 retains the 10.0 NT version. Its build number
            // (22000 and newer) distinguishes it from Windows 10.
            const char* product_name = "Windows";
            if (version.dwMajorVersion == 10 && version.dwMinorVersion == 0)
                product_name = version.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 3)
                product_name = "Windows 8.1";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 2)
                product_name = "Windows 8";
            else if (version.dwMajorVersion == 6 && version.dwMinorVersion == 1)
                product_name = "Windows 7";

            out << product_name << " (build " << version.dwBuildNumber << ")\\n";
        }
        else out << "Version information unavailable\\n";

        out << "\nPROCESSOR\n";
        out << "Architecture: ";
        switch (system.wProcessorArchitecture) {
            case PROCESSOR_ARCHITECTURE_AMD64: out << "x64"; break;
            case PROCESSOR_ARCHITECTURE_ARM64: out << "ARM64"; break;
            case PROCESSOR_ARCHITECTURE_INTEL: out << "x86"; break;
            default: out << "Unknown"; break;
        }
        out << "\nLogical processors: " << system.dwNumberOfProcessors << "\n";
        out << "Page size: " << system.dwPageSize << " bytes\n";

        out << "\nMEMORY\n";
        if (memory_ok) {
            out << "Physical total: " << bytes_to_text(memory.ullTotalPhys) << "\n";
            out << "Physical available: " << bytes_to_text(memory.ullAvailPhys) << "\n";
            out << "Memory load: " << memory.dwMemoryLoad << "%\n";
            out << "Virtual total: " << bytes_to_text(memory.ullTotalVirtual) << "\n";
            out << "Virtual available: " << bytes_to_text(memory.ullAvailVirtual) << "\n";
        } else out << "Memory information unavailable\n";

        out << "\nSTORAGE\n";
        const DWORD drives = GetLogicalDrives();
        if (drives == 0) out << "Drive list unavailable\n";
        else {
            for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
                if (!(drives & (1u << (letter - L'A')))) continue;
                wchar_t root[] = {letter, L':', L'\\', L'\0'};
                ULARGE_INTEGER available{}, total{}, free{};
                if (GetDiskFreeSpaceExW(root, &available, &total, &free)) {
                    out << static_cast<char>(letter) << ": total "
                        << bytes_to_text(total.QuadPart) << ", free "
                        << bytes_to_text(free.QuadPart) << "\n";
                }
            }
        }
        g_snapshot = out.str();
        return g_snapshot.c_str();
    }

    int STACKWELL_PLUGIN_CALL initialize(const StackwellHostApi* host)
    {
        if (!host || host->api_version < 2 ||
            host->struct_size < sizeof(StackwellHostApi) ||
            !host->register_page) return 1;
        g_host = host;
        static const StackwellPluginPage page{
            sizeof(StackwellPluginPage), "system-overview",
            "System Diagnostics", get_diagnostics_content
        };
        if (host->register_page(host->host_context, &page) != 0) {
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
    }

    const StackwellPluginDescriptor DESCRIPTOR{
        sizeof(StackwellPluginDescriptor), STACKWELL_PLUGIN_API_VERSION,
        "Diagnostics", "0.2.0", initialize, shutdown,
        "NULL.WORKSPACE",
        "Displays Windows OS, processor, memory and storage information.",
        "0.1.0"
    };
}

extern "C" STACKWELL_PLUGIN_EXPORT
const StackwellPluginDescriptor*
STACKWELL_PLUGIN_CALL stackwell_plugin_query(void)
{
    return &DESCRIPTOR;
}
