# Stackwell Plugins

Official public SDK, examples and community plugin catalog for Stackwell.

## Current Plugin API

The SDK header in `sdk/include/stackwell/plugin_api.h` defines Plugin API v3.

API v3 retains the v1 lifecycle and logging callbacks and the v2 page registration API, then adds page actions:
- `register_page(host_context, page)` registers a page during plugin initialization.
- Each page has a stable ID, title, UTF-8 content callback and optional action buttons.
- The host owns navigation and rendering; every registered page opens in its own application tab.
- Page actions are declared by the plugin and dispatched through its action callback.
- Page callbacks must return a pointer to plugin-owned text that remains valid until the next callback or plugin shutdown.
- API v1 and v2 plugins remain loadable; v1 has lifecycle/logging only, while v2 supports pages without actions.

## Diagnostics

The Windows Diagnostics plugin registers a **System Diagnostics** page with a lightweight Task Manager-style overview. It reports:
- Windows version and build, system uptime;
- total CPU load, processor architecture and logical processor count;
- physical RAM usage, available memory and total capacity;
- the full process list, including executable name, PID, sampled CPU usage and working-set memory;
- capacity and free space for up to three fixed drives.

The host refreshes plugin pages once per second. Diagnostics provides Name, CPU, Memory and PID sorting. Select a process row to enable **End task**, **Open folder** and **Properties** actions. End task asks for confirmation and blocks known critical/system processes and the host process. Windows may still deny access to protected processes. Per-process CPU and memory values can be unavailable or temporarily show zero. This release focuses on process management and the live system overview; startup-app management, services, GPU sensors and detailed per-resource graphs are not included yet.

## Build

CMake 3.25+ and a C++20 compiler:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Artifacts are written to `build/dist/plugins`. On Windows, install a plugin by copying its single DLL directly into Stackwell's configured `plugins` directory and restarting Stackwell.

## Security

Plugins are native in-process code and are not sandboxed. Install only trusted DLLs. SHA-256 verifies file integrity, not benign behavior.
