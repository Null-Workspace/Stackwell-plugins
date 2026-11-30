# Stackwell Plugins

Official public SDK, examples and community plugin catalog for Stackwell.

## Current Plugin API

The SDK header in `sdk/include/stackwell/plugin_api.h` defines Plugin API v2.

API v2 retains the v1 lifecycle and logging callbacks and adds declarative desktop pages:
- `register_page(host_context, page)` registers a page during plugin initialization.
- Each page has a stable ID, a title and a content callback.
- The host owns navigation and rendering; plugins return UTF-8 text content.
- Page callbacks must return a pointer to plugin-owned text that remains valid until the next callback or plugin shutdown.
- API v1 plugins remain loadable for lifecycle/logging compatibility, but cannot register pages.

## Diagnostics

The Windows Diagnostics plugin registers a **System Diagnostics** page with a lightweight Task Manager-style overview. It reports:
- Windows version and build, system uptime;
- total CPU load, processor architecture and logical processor count;
- physical RAM usage, available memory and total capacity;
- running process count and the six processes using the most working-set memory, with PID, memory and sampled CPU usage;
- capacity and free space for up to three fixed drives.

The host refreshes plugin pages once per second. Process access can be restricted by Windows, so some per-process memory or CPU values may be unavailable or temporarily show zero. This is a lightweight overview, not a full Task Manager replacement: it does not terminate processes or display CPU temperature, clock speeds, GPU sensors, startup apps or detailed per-process graphs.

## Build

CMake 3.25+ and a C++20 compiler:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Artifacts are written to `build/dist/plugins`. On Windows, install a plugin by copying its single DLL directly into Stackwell's configured `plugins` directory and restarting Stackwell.

## Security

Plugins are native in-process code and are not sandboxed. Install only trusted DLLs. SHA-256 verifies file integrity, not benign behavior.
