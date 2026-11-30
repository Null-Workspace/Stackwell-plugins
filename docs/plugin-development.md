# Plugin development

## Plugin API v3

The public C ABI is defined in `sdk/include/stackwell/plugin_api.h`.

API v3 preserves the API v1 descriptor lifecycle and host logging callbacks, adds page registration through `StackwellHostApi::register_page` and optional plugin-defined page actions.

### Register a page

A plugin defines a static page descriptor and registers it from `initialize`:

```cpp
static const char* STACKWELL_PLUGIN_CALL page_content()
{
    return "A page supplied by this plugin.";
}

static const StackwellPluginPage page{
    sizeof(StackwellPluginPage),
    "overview",
    "My Plugin",
    page_content,
    nullptr, 0, nullptr // optional API v3 actions and callback
};

// During initialize:
if (host->register_page(host->host_context, &page) != 0)
    return 1;
```

The page ID may contain ASCII letters, digits, dot, underscore and hyphen. The title and ID are copied by the host during registration. The content callback returns a UTF-8, newline-separated text snapshot. The returned pointer must remain valid while the host reads it; a plugin-owned static or persistent string is recommended.

Pages are registered during plugin initialization. The host opens each registered page in its own application tab. API v3 pages may provide an array of action IDs and labels plus an action callback; the host renders those actions and forwards the selected ID to the plugin. The host owns the UI; plugins do not receive Direct2D objects or native window handles.

### Compatibility

- API v1 plugins continue to load with lifecycle and logging only.
- API v3 plugins must set descriptor `api_version` to `STACKWELL_PLUGIN_API_VERSION`.
- Check `host->struct_size` before reading API v3 fields.
- Never pass STL objects or C++ exceptions across the ABI.
- Do not retain host pointers after shutdown.

## Build and install

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Copy the resulting single DLL into the configured Stackwell `plugins` directory and restart the host.

## Security

Plugins execute native code in the host process with the host's permissions. There is no sandbox. Only install code from sources you trust.
