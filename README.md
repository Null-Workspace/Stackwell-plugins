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

The Windows Diagnostics plugin registers a **System Diagnostics** page. It reports:
- Windows version and build;
- native processor architecture, logical processor count and page size;
- physical and virtual memory totals/availability and current memory load;
- mounted drive total and free capacity.

The page refreshes its snapshot when the host renders it. Unsupported or failed queries are reported as unavailable. This is system inventory, not continuous sensor telemetry: CPU temperature, clock speeds, GPU sensors and per-process monitoring are not included.

## Build

CMake 3.25+ and a C++20 compiler:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Artifacts are written to `build/dist/plugins`. On Windows, install a plugin by copying its single DLL directly into Stackwell's configured `plugins` directory and restarting Stackwell.

## Security

Plugins are native in-process code and are not sandboxed. Install only trusted DLLs. SHA-256 verifies file integrity, not benign behavior.
