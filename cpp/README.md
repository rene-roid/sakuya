# Sakuya in C++

The server as one executable: C++20, SQLite, libvips and onnxruntime, with the web UI compiled in. ffmpeg,
ffprobe, gallery-dl and curl are run as programs.

## Build

Needs CMake 3.25, Ninja and a C++20 compiler (GCC 13, Clang 17 or MSVC 2022). Libraries are downloaded by
CMake, pinned by hash.

```sh
bun run build                                  # the web UI, from the repository root
cmake -S cpp -B cpp/build -G Ninja
ninja -C cpp/build
cpp/build/sakuya
```

CMake targets: `sakuya` (the server), `sakuya_desktop` (the desktop app), `sakuya_tests`.

Tests: `cpp/build/sakuya_tests`, or `sakuya_tests <suite> ["part of a name"]`. A file in `tests/` is a suite.

### Packages

`cpp/package.sh <platform>` builds everything for release: `cpp/dist/Sakuya-server-<version>-<platform>` with
its archive, and `desktop/stage/<platform>` for [the desktop packages](../desktop/README.md).
`cpp/tools/smoke.sh <folder>` starts the result and scans a picture and a video with it.

| Platform | Built with |
| --- | --- |
| `linux-x64`, `linux-arm64` | the manylinux_2_28 image, so it runs on glibc 2.28 and later |
| `win32-x64` | MinGW UCRT on Debian trixie (`cmake/mingw.cmake`) |
| `darwin-arm64` | Xcode's Clang. Not released and not in CI: it compiles, but was never seen running |

## Layout

| Folder | What |
| --- | --- |
| `src/core` | No knowledge of Sakuya: database, HTTP, images, processes, text, files, the lock |
| `src/app` | Start-up, settings, sign-in, jobs, the database schema |
| `src/lib` | Shared by services and routes: media rows, id sets, ordering |
| `src/services` | The work: scanning, thumbnails, tags, models, downloads |
| `src/routes` | One file per part of the API |
| `desktop` | The desktop app: starts the server, shows it in a window (WebKitGTK or WebView2), tray, updates |
| `tests` | One suite per file |
| `packaging` | What the Linux packages add: menu entry, service, installer |
| `tools` | Scripts of the build and the packages |

## The window

It has no title bar of the system's. The page draws one: `WindowFrame.tsx` has the buttons, and the top
60 pixels of the page move the window. It talks to the app through `window.sakuyaDesktop`, which `PAGE_SCRIPT` in
`desktop/main.cpp` defines and `apps/web/src/lib/desktop.ts` describes. In a browser that is missing, and so are
the buttons. A new full-screen part of the page needs `data-window-drag`, and room for the buttons in its top
right corner (`--frame-w`, `--frame-h`).

## Rules

- **One lock.** Handlers, jobs and timers hold the app lock (`core/lock.hpp`), so state needs no lock of its
  own. Slow work that touches none of it (files, ffmpeg, a model, hashing) goes in a scope with
  `Unlocked u;`. What was read before such a scope may be out of date after it: look again before writing.
- **Finish a query before writing** to what it reads. A `Cursor` left open keeps its read going.
- **Paths are UTF-8 strings.** Use `core/paths.hpp`; never hand a `std::string` to `std::filesystem` or
  `fopen`, which read it in the system's code page on Windows.
- **Errors:** `HttpError(status, message)` for what a client may see. Read input with `Input`.
- **The API stays as it is.** Same routes, fields, order of fields, status codes and messages as the web UI
  expects; types are in `packages/shared`.
- **Portable.** Builds on Linux, macOS and Windows. `#ifdef` belongs in `core`, `app/launcher` and `app/limits`.
