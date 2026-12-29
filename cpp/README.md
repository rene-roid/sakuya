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

Tests: `cpp/build/sakuya_tests`, or `sakuya_tests <suite> ["part of a name"]`. A file in `tests/` is a suite.

## Layout

| Folder | What |
| --- | --- |
| `src/core` | No knowledge of Sakuya: database, HTTP, images, processes, text, files, the lock |
| `src/app` | Start-up, settings, sign-in, jobs, the database schema |
| `src/lib` | Shared by services and routes: media rows, id sets, ordering |
| `src/services` | The work: scanning, thumbnails, tags, models, downloads |
| `src/routes` | One file per part of the API |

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
