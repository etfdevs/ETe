# Changelog

All notable user-facing changes to ETe are documented in this file.

This is an initial draft for the next release. Entries are grouped by user
impact; renderer fog/dlight, decal, Vulkan and experimental OpenAL work are
intentionally omitted while that work is still in progress.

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
