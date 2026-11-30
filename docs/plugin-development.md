# Plugin development

## Plugin API v2

The public C ABI is defined in `sdk/include/stackwell/plugin_api.h`.

API v2 preserves the API v1 descriptor lifecycle and host logging callbacks, and adds page registration through `StackwellHostApi::register_page`.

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
    page_content
};

// During initialize:
if (host->register_page(host->host_context, &page) != 0)
    return 1;
```

The page ID may contain ASCII letters, digits, dot, underscore and hyphen. The title and ID are copied by the host during registration. The content callback returns a UTF-8, newline-separated text snapshot. The returned pointer must remain valid while the host reads it; a plugin-owned static or persistent string is recommended.

Pages are registered during plugin initialization. The host displays registered pages inside the Plugins view, below the plugin inventory. The host owns the UI; plugins do not receive Direct2D objects or native window handles.

### Compatibility

- API v1 plugins continue to load with lifecycle and logging only.
- API v2 plugins must set descriptor `api_version` to `STACKWELL_PLUGIN_API_VERSION`.
- Check `host->struct_size` before reading API v2 fields.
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
