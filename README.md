<div align="center">

<img src="apps/web/public/icon.png" width="96" alt="Sakuya" />

# Sakuya

**A self-hosted media library that tags itself.**

Point it at folders of images and videos — it scans, thumbnails, and auto-tags your
collection with an AI booru-style tagger, then gets out of your way.

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599c?logo=cplusplus&logoColor=white)](https://isocpp.org)
[![React](https://img.shields.io/badge/React-18-61dafb?logo=react&logoColor=black)](https://react.dev)
[![SQLite](https://img.shields.io/badge/db-SQLite-003b57?logo=sqlite&logoColor=white)](https://www.sqlite.org/)
[![License](https://img.shields.io/badge/license-MIT-blue)](#license)

</div>

---

## Screenshots

**The app** — in a window with a title bar of its own, in either of its two looks

| | |
|---|---|
| <img src="docs/screenshots/app-explore.webp" alt="Explore in the app" /> | <img src="docs/screenshots/app-glass.webp" alt="The dashboard in the Liquid Glass look" /> |
| <img src="docs/screenshots/app-viewer.webp" alt="A picture opened in the app" /> | <img src="docs/screenshots/app-menu.webp" alt="The menu next to the window buttons" /> |

<table>
<tr>
<td width="50%">

**Dashboard** — libraries, continue watching, recently viewed/added
<img src="docs/screenshots/dashboard.png" alt="Dashboard" />

</td>
<td width="50%">

**Explore** — tag sidebar, filters, search-as-you-type
<img src="docs/screenshots/board.png" alt="Explore" />

</td>
</tr>
<tr>
<td colspan="2">

**Downloader** — batch downloads via gallery-dl, with a live console
<img src="docs/screenshots/downloader.png" alt="Downloader" />

</td>
</tr>
</table>

<sub>Pictures in the app: [Pepper&Carrot](https://www.peppercarrot.com) by David Revoy (CC BY 4.0) and sample photos.</sub>

## Features

- 🗂 **Libraries** — organize media into libraries backed by watched folders, with auto-scan that cleans up missing files and thumbnails; drag to reorder, rename inline
- 🤖 **AI Tagging** — auto-tags images with a booru-style ONNX model (WD SwinV2), sorted into rating / character / general tag groups, with separate confidence thresholds for character and general tags; swap in a different tagger model from Settings
- 🎞 **Video Tagging** — videos are tagged from five frames spread across them, skipping frames that repeat one already scored
- ✍️ **Manual Tags** — add, edit, or promote your own tags alongside the AI-generated ones; an AI tag you remove stays off after a re-tag, and any tag can get a display name
- 🔗 **Tag Merges & Implications** — booru-style siblings and implications: merge an alias into its tag, and have a character imply its series
- 🏷 **gallery-dl Metadata** — downloads keep their site's artist, series, character and general tags plus a link back to the post
- 🧑‍🤝‍🧑 **Characters** — opt-in detection that finds characters in your images, groups each one across the library, and turns a named group into a character tag
- 🔎 **Explore & Search** — indexed full-text search with tag autocomplete, removable filter chips, and saved searches you can replay from the sidebar
- 💬 **Search by Description** — opt-in CLIP search: type "a witch flying on a broom" and get the pictures that show it
- ✨ **Discover** — an opt-in recommendation feed built from what you like, watch and linger on, with shelves, "More like this", boost / less / mute per tag, "Not interested", and a feed that spreads out folders and near-duplicates
- 📌 **Boards** — hand-picked collections of media, managed straight from the viewer
- ❤️ **Likes** — heart anything from its thumbnail or detail view; liked media collects into its own library and filters Explore
- ☑️ **Multi-select & Bulk Actions** — tag, like, rename (pattern or regex), re-tag, regenerate thumbnails, add to boards or delete many files at once, each behind a preview of what will change
- ▶️ **Continue Watching** — resumes videos where you left off, updates live, and won't re-add a video that just autolooped
- 🔍 **Duplicate & Similar Detection** — scan a library and review duplicates/near-duplicates side by side on their own page, batch-delete what you don't need
- 🗑 **Trash** — deletes go to a trash for 30 days and restore with their tags, like and boards
- 💾 **Backups** — scheduled database backups that keep the newest few
- 📤 **Uploads** — drop files onto a library, with progress that follows you around the app
- 🖼 **Thumbnails** — automatic thumbnails for images and video (libvips + FFmpeg), with an opt-out if you'd rather serve originals; hover a video card to scrub through its frames
- ⬇️ **Downloader** — batch-download from URLs with gallery-dl (auto-installed), cookie file support, an interactive console, and live progress over SSE
- 🎬 **Transcoding** — browser-incompatible video formats are converted to mp4 in the background and served automatically
- 📊 **Job Tracking** — every scan/tag/thumbnail/download/model-download runs as a trackable background job
- 🔒 **Private by Default** — listens on loopback only; open it to your network with an optional password gate (signed, expiring sessions)
- 🎚 **Resource Limits** — one CPU budget sizes job concurrency and every thread pool, plus a real memory ceiling enforced by the OS
- ⚙️ **Searchable Settings** — every setting on one page, found by typing what you want to change
- 🖥 **Desktop App** — a window of its own on Windows and Linux, that updates itself; or use it from a browser, or as a server only

## Tech Stack

| Layer | Choice |
|---|---|
| Server | C++20, one executable with the web UI inside, SQLite |
| Desktop app | C++20 around the system's web view: WebKitGTK on Linux, WebView2 on Windows |
| Frontend | React 18 + Vite, React Router, Tailwind CSS |
| ML | ONNX Runtime, WD SwinV2 tagger, CCIP for characters, CLIP ViT-B/32 for search by description |
| Media processing | libvips (images), FFmpeg/FFprobe (video/transcoding) |
| Downloads | gallery-dl |

## Quick Start

Get it from the [releases page](https://github.com/rene-roid/sakuya/releases):

**The app**, in a window of its own:

| System | File |
|---|---|
| Windows 10 and 11 | `Sakuya-X.Y.Z-win-x64.exe` |
| Any Linux | `Sakuya-X.Y.Z-linux-x86_64.AppImage`: make it executable and start it |
| Debian 12, Ubuntu 22.04, Mint and newer | `Sakuya-X.Y.Z-linux-x64.deb`: `sudo apt install ./Sakuya-*.deb` |
| Fedora, openSUSE | `Sakuya-X.Y.Z-linux-x64.rpm`: `sudo dnf install ./Sakuya-*.rpm` or `sudo zypper install ./Sakuya-*.rpm` |
| Arch, Manjaro | `Sakuya-X.Y.Z-linux-x64.pkg.tar.zst`: `sudo pacman -U Sakuya-*.pkg.tar.zst` |
| Linux, without root | `Sakuya-X.Y.Z-linux-x64.tar.gz`: unpack it and run `./install.sh` |

**The server alone**, used from a browser:

| System | File |
|---|---|
| Linux (glibc 2.28 or newer) | `Sakuya-server-X.Y.Z-linux-x64.tar.gz` |
| Windows | `Sakuya-server-X.Y.Z-win32-x64.zip` |
| macOS 14 or later on Apple silicon | `Sakuya-server-X.Y.Z-darwin-arm64.tar.gz` |

For Linux on ARM there is an `arm64` file of each. The Arch one is built but not tried before a release.

The server needs nothing installed: unpack it, start `sakuya` (`sakuya-server.exe` on Windows) and open
`http://localhost:3777`. No configuration required to start. Its data goes to `~/.sakuya/` if that folder
exists, else to `data/` next to the program; Settings > System can move it.

Coming from 1.x? Your library stays, and a copy of it from before is kept as `backups/before-2.0.db`. See the
[notes of 2.0](apps/web/src/releases/2.0.0.md) for what each kind of install has to do.

From a checkout, `./setup.sh` gets the build for that version, `./run.sh` starts it and `./update.sh` pulls and
updates. `.bat` equivalents exist for Windows. To compile it yourself, see [cpp/README.md](cpp/README.md).

### Desktop app

It keeps its config and data in `~/.sakuya/`. The top bar moves the window, and the ⋯ menu next to the window
buttons has what the tray icon has: **Open in Browser**, **Start at Login**, updates and **Quit**. Closing the
window leaves Sakuya running in the tray.

| Start it with | To get |
|---|---|
| nothing | the app in its window |
| `--browser` | the page in your browser |
| `--server` | only the server and the tray icon |

On Linux these are also in the menu of its launcher. The `.deb`, `.rpm` and Arch packages have the server as
`sakuya-server` too, and a service for it: `systemctl --user enable --now sakuya-server`.

On Windows and from the AppImage the app updates itself: it downloads a new release in the background, backs up
the database, and restarts into it when you say so or on the next start. **Update Automatically** in the menu
turns this off. The other packages say when there is a new version, and are updated by installing it.

On Linux the window needs WebKitGTK, which the packages bring along; for the AppImage it is
`libwebkit2gtk-4.1-0` on Debian and Ubuntu, `webkit2gtk4.1` on Fedora and `webkit2gtk-4.1` on Arch. H.264 video
needs `gstreamer1.0-libav`. Without WebKitGTK, Sakuya opens in your browser instead. On Windows the app installs
WebView2 by itself in the rare case it is missing.

To release, commit the notes as `apps/web/src/releases/X.Y.Z.md`, then run the **Release** workflow
from the Actions tab (or `gh workflow run release.yml -f version=X.Y.Z`). It bumps `package.json`,
runs the checks, tags `vX.Y.Z`, builds every package and publishes the GitHub release.

### Docker

```bash
cp sakuya.config.example.json sakuya.config.json   # or ./setup.sh
docker compose up -d                               # web on :8080, API on :3777
```

Mount your media folders (and set `cpus` / `mem_limit`) in a `docker-compose.override.yml` — see
the comment at the top of [`docker-compose.yml`](docker-compose.yml). Library folders must be mounted
at the same absolute path they have on the host.

## Configuration

Everything is configured in one file, **`sakuya.config.json`** next to the program, or in the root of a
checkout — read by the server, the web dev server and Docker alike. It's created with the defaults on first run, is
gitignored, and every key is optional. Restart after editing it.

```json
{
  "$schema": "./packages/shared/sakuya.config.schema.json",
  "server": { "port": 3777, "host": "127.0.0.1", "dataDir": null, "https": false },
  "web": { "port": 5173 },
  "auth": { "enabled": false, "secret": "" },
  "limits": { "cpus": null, "memory": null }
}
```

| Setting | Default | Purpose |
|---|---|---|
| `server.port` | `3777` | API server port (the web dev server follows it). |
| `server.host` | `127.0.0.1` | Interface to bind. Set `0.0.0.0` to reach Sakuya from other machines — turn `auth` on first. |
| `server.dataDir` | `null` | DB, thumbnails, uploads and models. `null` = `~/.sakuya` if it exists, else `data` next to the program (`apps/server/data` in a checkout). |
| `server.https` | `false` | Mark the login cookie `Secure`. Only with HTTPS in front. |
| `web.port` | `5173` | Port of the web dev server. Not used otherwise: the server serves the web interface on its own port. |
| `auth.enabled` / `auth.secret` | `false` / `""` | Require a password. Changing the secret signs everyone out. Settings > Security sets or changes it (asking for the current one first); editing this file works too and applies without a restart, which is how you reset a forgotten one. |
| `limits.cpus` | `null` | CPU budget in cores (fractions allowed). Sizes job concurrency and ffmpeg/onnx/libvips threads. |
| `limits.memory` | `null` | Hard memory ceiling, e.g. `"2g"`, enforced via systemd (Linux) or a job object (Windows). |

The `$schema` line gives VS Code and JetBrains autocomplete and hover docs. Typos in a key are
logged; a value of the wrong type stops startup with the key named. Environment variables are
**not** read outside Docker — in Docker, `SAKUYA_*` variables override the file.

Upgrading from a `.env` setup? The first start migrates it into `sakuya.config.json` for you; delete
the `.env` files afterwards.

See **[docs/SETUP.md](docs/SETUP.md)** for the details: Docker overrides, how resource limits are
enforced per platform, the workspace layout, and which folders you should never touch by hand
(looking at you, `apps/server/data/`).

## Development

```bash
bun install && bun run build            # the web UI, which gets compiled in
cmake -S cpp -B cpp/build -G Ninja && ninja -C cpp/build
cpp/build/sakuya_tests                  # server tests, each suite with its own data folder

cpp/build/sakuya & bun dev:web          # the web dev server on :5173 proxies /api to it
bun typecheck && bun lint && bun run test
```

## API

The backend exposes a JSON API under `/api` — libraries, media, tags, boards, characters, Discover,
trash, backups, jobs, settings, the AI tagger, the downloader, dashboard stats, uploads, auth, and a
health check. Full reference with request/response shapes: **[docs/API.md](docs/API.md)**.

## More docs

| Doc | What's in it |
|---|---|
| [docs/SETUP.md](docs/SETUP.md) | Docker overrides, resource limits per platform, workspace layout |
| [docs/API.md](docs/API.md) | Every HTTP endpoint |
| [docs/video-tagging.md](docs/video-tagging.md) | How videos are tagged from several frames |
| [docs/semantic-search.md](docs/semantic-search.md) | Search by description: model, indexing, ranking |
| [docs/discover-tuning.md](docs/discover-tuning.md) | How Discover's ranking was tuned, and how to re-run the numbers |
| [docs/NOT-DONE.md](docs/NOT-DONE.md) | Known gaps from the 1.8.0 roadmap and what couldn't be tested |

## Project Structure

```
sakuya/
├── cpp/                   # The server and the desktop app (see cpp/README.md)
│   ├── src/
│   │   ├── routes/        # API endpoints
│   │   ├── services/      # Scanning, thumbnailing, tagging, downloading
│   │   ├── app/           # Start-up, settings, sign-in, jobs, database schema
│   │   └── core/          # HTTP, database, images, processes, files
│   ├── desktop/           # Window, tray, updates
│   └── tests/
├── apps/
│   ├── web/               # React frontend
│   │   └── src/
│   │       ├── routes/     # Pages
│   │       ├── components/
│   │       ├── hooks/
│   │       ├── lib/
│   │       └── releases/   # Release notes (one X.Y.Z.md per version) shown as "What's new"
│   └── server/            # The earlier Bun + Express server, kept for reference; no longer shipped
├── packages/shared/       # Types, config schema and utilities of the web interface
├── desktop/               # Turns a build into the desktop packages
├── docker/                # nginx config for the container build
├── docs/                  # Guides, API reference and screenshots
└── .github/workflows/     # CI, desktop builds and the manual Release workflow
```

## License

MIT — see [LICENSE](LICENSE).
