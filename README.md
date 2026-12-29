<div align="center">

<img src="apps/web/public/icon.png" width="96" alt="Sakuya" />

# Sakuya

**A self-hosted media library that tags itself.**

Point it at folders of images and videos — it scans, thumbnails, and auto-tags your
collection with an AI booru-style tagger, then gets out of your way.

[![Bun](https://img.shields.io/badge/runtime-Bun-f472b6?logo=bun&logoColor=white)](https://bun.sh)
[![TypeScript](https://img.shields.io/badge/TypeScript-5.9-3178c6?logo=typescript&logoColor=white)](https://www.typescriptlang.org/)
[![React](https://img.shields.io/badge/React-18-61dafb?logo=react&logoColor=black)](https://react.dev)
[![SQLite](https://img.shields.io/badge/db-SQLite-003b57?logo=sqlite&logoColor=white)](https://www.sqlite.org/)
[![License](https://img.shields.io/badge/license-MIT-blue)](#license)

</div>

---

## Screenshots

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
- 🖼 **Thumbnails** — automatic thumbnails for images and video (Sharp + FFmpeg), with an opt-out if you'd rather serve originals; hover a video card to scrub through its frames
- ⬇️ **Downloader** — batch-download from URLs with gallery-dl (auto-installed), cookie file support, an interactive console, and live progress over SSE
- 🎬 **Transcoding** — browser-incompatible video formats are converted to mp4 in the background and served automatically
- 📊 **Job Tracking** — every scan/tag/thumbnail/download/model-download runs as a trackable background job
- 🔒 **Private by Default** — listens on loopback only; open it to your network with an optional password gate (signed, expiring sessions)
- 🎚 **Resource Limits** — one CPU budget sizes job concurrency and every thread pool, plus a real memory ceiling enforced by the OS
- ⚙️ **Searchable Settings** — every setting on one page, found by typing what you want to change
- 🖥 **Desktop App** — Windows and Linux installers that update themselves in the background

## Tech Stack

| Layer | Choice |
|---|---|
| Runtime & package manager | [Bun](https://bun.sh) |
| Backend | Express + TypeScript, SQLite via Drizzle ORM |
| Frontend | React 18 + Vite, React Router, Tailwind CSS |
| ML | ONNX Runtime (`onnxruntime-node`), WD SwinV2 tagger, CCIP for characters, CLIP ViT-B/32 for search by description |
| Media processing | Sharp (images), FFmpeg/FFprobe (video/transcoding) |
| Downloads | gallery-dl |

## Quick Start

Needs **Bun 1.4.2 or newer** (`bun upgrade`) — older versions crash while thumbnailing and leak memory
while playing video on Windows.

```bash
bun install   # install deps for all workspaces
bun dev       # server on :3777, web on :5173 (Vite proxies /api)
```

Open `http://localhost:5173`. No configuration required to start — everything lives under
`apps/server/data/` by default, or in `~/.sakuya/` if that folder exists (`./setup.sh` offers to create
it, and Settings > System can move an existing library there).

Prefer scripts? `./setup.sh` installs Bun for you if it's missing, `./run.sh` starts dev, and
`./update.sh` pulls + reinstalls. `.bat` equivalents exist for Windows.

Optional, with a C compiler installed: `bun run build:native` makes search by description score about five
times faster. Docker and the desktop app include it.

### Desktop app

Each release attaches a Linux AppImage and a Windows installer (`.exe`) to its GitHub page. Both
bundle Bun and keep their config and data in `~/.sakuya/`. Closing the window leaves Sakuya running in
the tray. **Start at Login** in the tray menu (or the window's Sakuya menu) turns autostart on or off.
The app updates itself: it downloads a new release in the background, backs up the database, and
restarts into it when you say so or on the next start. **Update Automatically** in the tray menu turns
this off.
To build one locally: `cd desktop && npm ci && npm run stage && npm run dist`.

To release, commit the notes as `apps/web/src/releases/X.Y.Z.md`, then run the **Release** workflow
from the Actions tab (or `gh workflow run release.yml -f version=X.Y.Z`). It bumps `package.json`,
runs the checks, tags `vX.Y.Z`, builds both installers and publishes the GitHub release.

### Docker

```bash
cp sakuya.config.example.json sakuya.config.json   # or ./setup.sh
docker compose up -d                               # web on :8080, API on :3777
```

Mount your media folders (and set `cpus` / `mem_limit`) in a `docker-compose.override.yml` — see
the comment at the top of [`docker-compose.yml`](docker-compose.yml). Library folders must be mounted
at the same absolute path they have on the host.

## Configuration

Everything is configured in one file, **`sakuya.config.json`** in the repository root — read by the
server, the web dev server and Docker alike. It's created with the defaults on first run, is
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
| `server.dataDir` | `null` | DB, thumbnails, uploads and models. `null` = `~/.sakuya` if it exists, else `apps/server/data`. |
| `server.https` | `false` | Mark the login cookie `Secure`. Only with HTTPS in front. |
| `web.port` | `5173` | Web interface port. |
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
bun run test        # server tests (each suite boots its own server + DB)
bun typecheck
bun lint
bun format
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
├── apps/
│   ├── server/          # Bun + Express backend
│   │   └── src/
│   │       ├── routes/    # API endpoints
│   │       ├── services/  # Scanning, thumbnailing, tagging, downloading, job queue
│   │       └── db/        # Drizzle schema + SQLite connection
│   └── web/              # React frontend
│       └── src/
│           ├── routes/     # Pages
│           ├── components/
│           ├── hooks/
│           ├── lib/
│           └── releases/   # Release notes (one X.Y.Z.md per version) shown as "What's new"
├── packages/shared/      # Types, config schema and utilities shared between server and web
├── desktop/               # Electron shell: tray, auto-update, bundles Bun + the server
├── docker/                # nginx config for the container build
├── docs/                  # Guides, API reference and screenshots
└── .github/workflows/     # CI, desktop builds and the manual Release workflow
```

## License

MIT — see [LICENSE](LICENSE).
