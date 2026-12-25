# Changelog

All notable user-facing changes to ETe are documented in this file.

This is an initial draft for the next release. Entries are grouped by user
impact; decal, Vulkan and experimental OpenAL work are intentionally omitted
while that work is still in progress.

## Unreleased

### Work in progress

- Client-side Nuklear menus for ETe Settings and render statistics panels
  are still WIP and not final; they overlay independently of the mod's own
  menus and load screens.

### Added

- Nuklear download prompt and progress overlay for server-requested files,
  showing file name, progress, size, transfer rate and estimated time left.
  Supports Download, Skip and Abort actions, with Enter/Esc shortcuts and
  automatic confirmation when Nuklear is unavailable.
- Native HTTP downloads for server-requested files using the built-in Mongoose
  webserver (`sv_httpDownloads`, `sv_httpServerPort`), with client transport
  selection (`cl_downloadProtocol`) and fallback to legacy UDP downloads and
  `sv_wwwDownload` redirects.
- `BUILD_PARSER_TESTS` option and parser/lexer regression tests.
- `r_dlightMaxIntensity` cvar to cap non-directed per-pixel dynamic light
  intensity and suppress overbright flicker from mods that animate intensity;
  `0` disables the cap.

### Changed

- Server mod switches now stage the target mod while the current mod remains
  active; required files are downloaded and verified before the filesystem is
  switched. The previous mod is restored when disconnecting.
- Download handling validates downloaded archive checksums and cleans up stale
  temporary files on failure, abort, disconnect and shutdown.
- Client profile handling validates profile names, cleans up profile PID files
  in the correct game directory, and tolerates malformed/unknown `gameinfo.dat`
  entries without aborting startup.
- Filesystem handling validates game directories, download paths, cached paks
  and native library names more strictly.
- Native game modules are located and loaded more reliably, with failed loads
  no longer leaving a poisoned VM slot.
- Client shutdown, error handling, demo/cinematic queuing and AVI/WAV recording
  teardown have been hardened across normal exit, disconnect and mod switches.
- Windows and Unix platform code has improved game-module loading, URL opening,
  console/window shutdown and deferred signal handling.
- Key names and text input handling have been localized for French, German,
  Italian and Spanish, with improved SDL2/SDL3 text-input and gamepad UI
  behavior.
- CMake now derives release/version metadata from `VERSION.txt` (with Git build
  identity and release-tag detection), uses consolidated dependency modules,
  and generates version resources for Windows/macOS and `ete_version.json`.
- Discord Rich Presence integration now supports bundled, system or
  dynamically loaded `discord-rpc` libraries and cleans up its runtime state.
- OpenGL `r_dlightMode` behavior is now consistent: directed lights keep
  vanilla-style lighting in all modes (BSP world/brush models use the
  multiplicative directed ARB path, non-BSP models use entity lighting). Mode 1
  applies per-pixel pmlight ball/linear lights to world and brush models with
  models on entity lighting, while mode 2 adds per-pixel pmlight ball/linear
  lights on MD3/MDC/MDM/MDS/IQM/CMesh models. Junior lights
  (`REF_JUNIOR_DLIGHT`) remain entity-lighting only.
- Dynamic light scaling (`r_dlightScale`, `r_dlightIntensity`,
  `r_dlightMaxIntensity`) is applied while collecting pmlight draws instead of
  mutating submitted scene lights, preserving original values for entity
  lighting and directed-light flicker amplitude.
- OpenGL renderer fog handling now matches vanilla across dynamic server fog
  (`target_fog`), brush/global fog volumes, multi-stage shaders and the VBO/ARB
  programs, including per-stage fog enable, fog color adjustment on blended
  stages, `r_lightmap` and `r_wolffog 0`. The current dynamic/global fog state
  is recorded and replayed across `vid_restart` without depending on mod
  configstring slot layouts.

### Fixed

- Fixed parser/lexer handling for malformed inputs and added regression tests.
- Fixed malformed profile names and PID files causing writes or deletes in
  unintended directories.
- Fixed download queue cleanup after rejected or truncated pak files and bad
  checksums.
- Fixed repeated/incomplete native module loading and renderer restart
  leftovers in client/server lifecycle paths.
- Fixed missing or stale WAV/demo/cinematic state across disconnects and
  shutdown.
- Fixed OpenGL dynamic lighting for directed-light orientation and brightness,
  `r_dlightMode 0` normals on BSP surfaces, pmlight brush and game model
  coverage, model lighting-stage fallback for shaders without a lightmap stage,
  and `cg_shadows 2` shadow direction with directed, linear and pmlight lights.
- Fixed `r_fastsky` full-screen clears wiping mirror views; the fastsky clear
  color is now applied once before views are rendered.
- Fixed zero-duration fog switches taking effect a frame late.
- Fixed global fog updates on maps without a BSP global fog volume.
