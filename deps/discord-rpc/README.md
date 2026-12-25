# Bundled discord-rpc

Prebuilt Discord RPC release binaries used when `USE_INTERNAL_DISCORD` is
enabled. The sources are never built here.

## Layout

```text
deps/discord-rpc/
  include/                       shared headers
  def/discord-rpc.def            export list used to generate import libraries
  linux/x86/libdiscord-rpc.so
  linux/x64/libdiscord-rpc.so
  windows/msvc/x86/discord-rpc.dll
  windows/msvc/x64/discord-rpc.dll
  windows/mingw/x86/discord-rpc.dll
  windows/mingw/x64/discord-rpc.dll
```

Only dynamic libraries are kept. The upstream static Windows libraries were
built with the VS2015 toolset and cannot be linked with current MSVC versions,
so they are intentionally not bundled.

CMake generates the Windows import library (`discord-rpc.lib` for MSVC or
`libdiscord-rpc.dll.a` for MinGW) from `def/discord-rpc.def` at configure time.
Import libraries are build artifacts and must not be committed here.

Linux uses a system discord-rpc when one is found. If it is missing and
`USE_INTERNAL_DISCORD=ON` is set, the bundled shared object is deployed next
to the client and loaded at runtime. The x86 copy is kept because 32-bit
discord-rpc packages are not commonly available.

## Updating

Replace the matching platform/compiler/architecture DLLs or shared objects
from the upstream discord-rpc release package. Keep the headers from the same
release and update `def/discord-rpc.def` if the exported API changes.
