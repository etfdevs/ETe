# AGENTS.md - ETe Engine Development Guidelines

## Project Context
- ETe (`2.60e`, see `cmake/identity.cmake`) is a modern Wolfenstein: Enemy Territory engine (an id Tech 3 / Quake 3 fork), based on [Quake3e](https://github.com/ec-/Quake3e) and ioquake3 with selected ET:Legacy fixes. The basegame is `etmain` and the URL protocol-handler scheme is `et`.
- **Engine only**: this repository contains no game content and no game/mod logic. Mods ship as native shared libraries (`.dll` / `.so`) and talk to the engine across the `syscall` / `vmMain` boundary.
- **No QVM bytecode support**: `vmInterpret_t` only defines `VMI_NATIVE` (`src/qcommon/qcommon.h`), and `VM_Create` is always called with it. Do not reintroduce the QVM interpreter or `vm_*` opcode handling.
- **Mod-facing headers**: `src/cgame/cg_public.h`, `src/game/g_public.h`, `src/game/bg_public.h`, `src/ui/ui_public.h`. Those three directories contain *only* these headers. Their layouts are ABI: never reorder, remove, resize or repurpose existing fields; append new fields at the end.
- **Optional integrations are compile-time flags**: OpenAL (`USE_OPENAL`, `snd_openal.c` + `qal.c`), Discord RPC (`USE_DISCORD`, `cl_discord.c`), Mongoose (`USE_MONGOOSE`, dedicated web server + client downloader), libcurl HTTP downloads (`USE_CURL`, `src/qcommon/net_http.c` + `src/client/cl_curl.c`). The OpenAL and Discord options are currently commented out in `CMakeLists.txt` / `cmake/libraries/all.cmake`, so those sources are compiled only after re-enabling the option.

## Language & Style
- Strict C11 (`CMAKE_C_STANDARD 11`). No C++ features, classes, STL, or RAII in engine sources.
- Formatting: `.clang-format` / `.clang-tidy` live in `src/`. It is LLVM-based with tabs, 120-column limit, braces on their own line (Linux style), spaces inside parentheses/brackets, and derived pointer alignment. Match the surrounding code; never reformat unrelated legacy code.
- Naming follows id Tech conventions: subsystem prefixes (`Com_`, `FS_`, `SV_`, `CL_`, `CG_`, `R_`, `Hunk_`, `Z_`), `cvar_t *name` with a matching `nameCvar` where applicable, file-local statics prefixed `s_`.

## Directory Layout
All engine code lives in `src/`:

| Path | Purpose |
| --- | --- |
| `src/qcommon/` | Shared engine core: cvars, commands, filesystem/pk3, network, HTTP (`net_http.c`), VM loader, zone/hunk memory, math, parser. |
| `src/client/` | Client engine: input, sound, UI/cgame dispatch, parsing, console, video capture, curl downloads (`cl_curl.c`), Discord, OpenAL. |
| `src/server/` | Server engine: client management, snapshots, world, bots. Also linked into the listen-server client. |
| `src/cgame/`, `src/game/`, `src/ui/` | Public mod interface headers only (no implementation). |
| `src/renderercommon/` | Renderer types/utilities shared by the renderers (no API-specific code). |
| `src/renderer/` | OpenGL 1.x renderer. |
| `src/renderervk/` | Vulkan renderer. Work in progress; not production-ready. GLSL sources and prebuilt SPIR-V live in `src/renderervk/shaders/` and are stringified at build time via `cmake/utils/*shader*.cmake`. |
| `src/renderer2/` | ioquake3 OpenGL2 renderer sources, **not referenced by CMake** (inactive). Leave alone unless asked. |
| `src/sdl/`, `src/sdl3/` | SDL2 and SDL3 platform backends. SDL3 is the default (`USE_SDL3=ON`). |
| `src/win32/` | Native Windows platform layer (`WinMain`, window, input, sound, console). Used when no SDL backend is selected. |
| `src/unix/` | POSIX/Linux platform layer (`main`, signals). |
| `src/asm/` | x86/x64 assembly (`common_x64.asm`, `snd_mix_*.s`, `qasm.h`). |
| `src/ft2/` | Bundled Legacy FreeType sources. Ignore, will be removed. Treat as vendored. |
| `src/discord/` | Prebuilt Discord RPC binaries and headers. |
| `src/sys/` | Empty legacy directories (`unix/`, `win32/`). Nothing is built from here. |
| `deps/` | Third-party sources (libjpeg, SDL, mongoose, openal-soft, discord-rpc). |
| `cmake/` | All build logic: `compilers/`, `platforms/`, `libraries/`, `toolchains/`, `utils/`. |
| `docs/`, `scripts/`, `misc/` | User docs, packaging/deploy scripts, icons and desktop assets. |

## Build System (CMake)
- CMake >= 3.25. Windows uses the Visual Studio generator (MSVC); non-Windows uses Ninja.
- Dependencies: SDL2 or SDL3 for the client, libjpeg, and **libcurl, which is mandatory for any client build**. On Windows curl 8.21.0 is fetched as source via `FetchContent` (static, Schannel); everywhere else `cmake/libraries/curl.cmake` does `find_package(CURL REQUIRED)`, so the system dev package must be installed (`libcurl4-openssl-dev` on Debian/Ubuntu, `curl` on Arch, Xcode/Homebrew on macOS). Mongoose 7.22 is also fetched via `FetchContent` when `USE_MONGOOSE=ON`.
- Windows (CI-parity command):
  ```
  cmake -B build -S . -G "Visual Studio 18 2026" -A Win32 -DUSE_SDL3=TRUE -DUSE_RENDERER_DLOPEN=TRUE -DET_PATH="<ET install>"
  cmake --build build --config Release --parallel
  ```
- Linux / *nix:
  ```
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build --parallel
  ```
  32-bit cross builds use `-DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/cross-x86-linux.cmake` (or a `cross-mingw-*` toolchain). SDL-less builds are supported with `-DUSE_SDL2=OFF -DUSE_SDL3=OFF` (falls back to `src/win32/`/`src/unix/`).
- **Source lists are explicit — no globbing.** A new `.c`/`.h` file only gets compiled if it is added to `cmake/client.cmake`, `cmake/server.cmake`, `cmake/shared_sources.cmake`, or the relevant `cmake/platforms/*.cmake` list.
- Artifacts land in `build/ETe/` (client `ETe[.x64].exe`, dedicated `ETe.ded[.x64].exe`, renderer libraries `ETe_*`).
- Key options (defined in `CMakeLists.txt` / `cmake/identity.cmake`): `BUILD_SERVER`, `BUILD_CLIENT`, `BUILD_RENDERER_OPENGL`, `BUILD_RENDERER_VULKAN`, `RENDERER_DEFAULT` (`opengl`/`vulkan`), `USE_SDL2`, `USE_SDL3`, `USE_WASAPI`, `USE_RENDERER_DLOPEN`, `USE_INTERNAL_LIBS`/`USE_INTERNAL_SDL`/`USE_INTERNAL_JPEG`/`USE_INTERNAL_DISCORD`, `USE_MONGOOSE`, `USE_SANITIZERS` (+ `USE_ASAN`/`USE_LSAN`/`USE_UBSAN`), `USE_ARCHLESS_FILENAMES`, `DEFAULT_MOD`.
- **Ignore the legacy build helpers**: `BUILD.md`, `cmake_build.bat`, `src/*_build.sh` (`linux_build.sh`, `x64_build.sh`, `combo_build.sh`, `clang_build.sh`), `PKGBUILD` and `scripts/*` are outdated and are not a source of truth. Only `CMakeLists.txt`, `cmake/` and `.github/workflows/ci.yml` are authoritative (`BUILD.md`, for example, still mentions `BUILD_DEDSERVER`, `DYNAMIC_RENDERER` and `cmake/toolchains/linux-i686.cmake`, none of which exist).
- **No automated test suite.** Validate changes by compiling; CI builds Linux x86/x86_64 (Ninja + SDL2) and Windows MSVC Win32/x64 with SDL3 on and off, plus MinGW x86_64 with SDL disabled. Keep new build logic portable, pure CMake — no ad-hoc scripts or prebuilt binary wrappers.
- Several sources sit in the tree without being referenced by any CMake list (`src/client/cl_dlmenu.c`, `cl_wav.c`, `splines.c`, `snd_openal_old.c`, `src/sdl*/sdl_dialog.c`, `src/qcommon/log.c`, `src/qcommon/json.h`, `src/qcommon/vm_ext.h`). They are WIP: do not delete or rewire them unless asked.

## Memory & Resource Allocation
- Never use raw `malloc()` / `calloc()` / `realloc()` / `free()` in engine code. Use `Z_Malloc` / `Z_Free` / `Hunk_Alloc` according to subsystem lifetime.
- Keep Vulkan resource lifecycles inside `src/renderervk/`; do not leak Vulkan/API-specific details into `src/renderercommon/`.

## Rules for AI Agent Contributions
1. **Scope minimization**: only edit the files required for the task. Do not reformat unrelated code, rename established structs, or "clean up" legacy files.
2. **Preserve ABI**: shared headers (`q_shared.h`, `cg_public.h`, `g_public.h`, `bg_public.h`, `ui_public.h`, `qcommon.h`) and `syscall`/`vmMain` signatures must stay compatible with existing native mods.
3. **Platform work**: prefer SDL3 (`src/sdl3/`) for new window/input/audio code; use `src/win32/` or `src/unix/` only when strict OS integration is required. Keep the SDL2 backend building when touched.
4. **Inactive code**: `src/renderer2/`, `src/renderervk/` and vendored code (`src/ft2/`, `deps/`) are not general-purpose cleanup targets.
5. **Don't break the build config**: new source files must be registered in the matching `cmake/` list, and new third-party code belongs in `deps/` wired through `cmake/libraries/`.

<!-- CODEGRAPH_START -->
## CodeGraph

In repositories indexed by CodeGraph (a `.codegraph/` directory exists at the repo root), reach for it BEFORE grep/find or reading files when you need to understand or locate code:

- **MCP tool** (when available): `codegraph_explore` answers most code questions in one call — the relevant symbols' verbatim source plus the call paths between them, including dynamic-dispatch hops grep can't follow. Name a file or symbol in the query to read its current line-numbered source. If it's listed but deferred, load it by name via tool search.
- **Shell** (always works): `codegraph explore "<symbol names or question>"` prints the same output.

If there is no `.codegraph/` directory, skip CodeGraph entirely — indexing is the user's decision.
<!-- CODEGRAPH_END -->
