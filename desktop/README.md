# Desktop packages

The desktop app itself is in `cpp/desktop`. This folder only turns a finished build into packages. The AppImage
and the Windows installer are electron-builder's. electron-builder does that because every installed copy updates through the files it writes
(`latest-linux.yml`, `latest.yml`) and its Windows installer; it packs the folder as it is, and nothing of
Electron is in it.

```sh
bun run build                   # the web UI, from the repository root
cpp/package.sh linux-x64        # or win32-x64: fills desktop/stage/<platform>
cd desktop && npm ci
npm run dist:linux              # or dist:win, on Windows
```

The other Linux packages come from `cpp/tools/linux-packages.sh linux-x64`: a `.deb`, an `.rpm`, an Arch package
and an archive with an `install.sh`, all from the files in `cpp/packaging`. They end up in `desktop/dist` too.

`cpp/tools/try-linux.sh desktop/dist` installs each of them in a container of its distribution, starts the app
and takes a picture of the window. `cpp/tools/try-windows.ps1` does that for the installer, on Windows.
