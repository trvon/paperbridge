# Profiling

The MCP tool `backend_info` (`serve --profile full`) has queue time and time to first byte per
source since the server started, under `request_router.components`.

Build with symbols and optimization, then sample:

```bash
export PKG_CONFIG_PATH="$PWD/target/cpp-deps"
meson setup target/cpp-profile --buildtype=release -Ddebug=true
meson compile -C target/cpp-profile
samply record target/cpp-profile/paperbridge-cpp papers search "attention" --cache only
```

On macOS also `xcrun xctrace record --template 'Time Profiler' --launch -- PROGRAM ...`.

Compare two programs on the same calls, against a server on this computer:

```bash
python3 scripts/dev/profile_compare.py --help
```

Results so far: [cpp-mcp.md](../audits/cpp-mcp.md), [cpp-core.md](../audits/cpp-core.md).
