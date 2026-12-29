# Desktop packages

The desktop app itself is in `cpp/desktop`. This folder only turns a finished build into the AppImage and the
Windows installer. electron-builder does that because every installed copy updates through the files it writes
(`latest-linux.yml`, `latest.yml`) and its Windows installer; it packs the folder as it is, and nothing of
Electron is in it.

```sh
bun run build                   # the web UI, from the repository root
cpp/package.sh linux-x64        # or win32-x64: fills desktop/stage/<platform>
cd desktop && npm ci
npm run dist:linux              # or dist:win, on Windows
```
