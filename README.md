# Prospero Wrapped

A "year in review" slideshow for jailbroken PS5 consoles, built from data stored on the console, for every user on it. No PSN account or Sony servers needed.

<p align="center">
  <a href="docs/demo.mp4"><img src="docs/demo.webp" alt="Prospero Wrapped demo: user picker and animated slides" width="720"></a>
  <br><sub>Demo with made-up users and games. <a href="docs/demo.mp4">Watch the full 51-second video</a>.</sub>
</p>

## How it works
```
PS5 ── prospero-wrapped.elf (payload, port 8686) ── read-only API ──► your phone/PC browser
                                                                 ├─ "Who's watching?" user picker
                                                                 ├─ analyzer (runs in the browser)
                                                                 └─ animated slideshow
```
- **payload/**: a small C web server for the PS5, built with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk). It embeds the web app and answers read-only SQL on two system databases. Nothing on the console is ever written.
- **web/index.html**: the app. Served by the payload it runs in *live mode*; opened locally next to a `data.js` file it just plays that data.

## Data sources (per user)
| Stat | Source | Notes |
|---|---|---|
| Users | `/user/home/<8-hex id>/` + `sceUserServiceGetUserName` | |
| Profile picture, Online ID | `/system_data/priv/cache/profile/0x<ID>/avatar.png`, `online.json` | only users with a cached PSN profile |
| Game names | `app.db` tables with `titleId` + `titleName` | |
| Hours per game | `app.db` per-user table with `playedTimeOnConsole` | **lifetime** total; filtered to games last played in the chosen year when the table has a last-played column |
| Sessions, months, hour of day, streak, longest session | `sl2_log.db` `tbl_log`, event `ApplicationSessionEndBi` | the console keeps only **weeks** of sessions |
| Icons | `/user/appmeta/<TITLE_ID>/icon0.png` | |
| Names of uninstalled games | `param.json` in `/user/appmeta/<ID>/` or `/system_data/priv/appmeta/<ID>/`, else asked once and kept in the browser | |
| Trophies | not yet | PS5 trophy progress is in binary `trophy2/.../TRPTITLE.DAT` files, not SQLite |

Paths and schema notes come from [phantomptr/ps5upload](https://github.com/phantomptr/ps5upload) (GPLv3), which reads these on 13.60 consoles. Table and column names are found by shape at runtime, not hard-coded.

## Use it
1. Jailbreak the console, load kstuff (or your HEN; the payload needs kernel R/W to read system databases) and start an ELF loader (port 9021).
2. Send `prospero-wrapped.elf`, using your payload sender or `make -C payload send PS5_HOST=<PS5 IP>`.
3. On your phone or PC (same network) open `http://<PS5 IP>:8686`.
4. Pick a user and a year. When you're done, open `http://<PS5 IP>:8686/api/quit` to stop the payload.

If something comes out empty, press **Download diagnostics** on the user screen. It saves the table and column names, the shape of the session log (key names, value types and timestamps, no ids or names) and a folder listing, which is what's needed to adjust the analyzer.

## Build
```bash
cd payload
./fetch-sqlite.sh                                  # SQLite amalgamation -> third_party/sqlite3
make PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk          # -> prospero-wrapped.elf
make host                                          # Linux build for testing
WRAPPED_ROOT=/path/to/fake/console ./prospero-wrapped-host   # serves a fake console tree on :8686
```

## Releases
GitHub Actions (`.github/workflows/build.yml`) builds the payload with ps5-payload-sdk v0.50 on every push and pull request and runs a smoke test against the Linux build. The ELF, the standalone web page and `SHA256SUMS` are kept as a workflow artifact.

To publish a release, push a version tag:
```bash
git tag v1.0.0 && git push origin v1.0.0
```
The release gets `prospero-wrapped.elf`, `prospero-wrapped-web.html` and `SHA256SUMS`, with notes generated from merged pull requests. A tag with a hyphen (`v1.1.0-beta1`) is published as a pre-release. The version shows in the console notification when the payload starts.

## API (payload)
| | |
|---|---|
| `GET /api/users` | `{elevated, users:[{id, uid, name, onlineId, firstName, lastName, avatar}]}` |
| `POST /api/sql?db=app\|sl2` | body: one read-only SQL statement → `{columns, rows, truncated}` |
| `GET /api/ls?path=` | folder listing under `/user/home`, `/user/appmeta`, `/user/trophy[2]`, `/system_data/priv/mms` |
| `GET /api/file?path=` | files under `/user/appmeta` (icons) |
| `GET /api/avatar?id=` | a user's profile picture |
| `GET /api/quit` | stop the payload |

The server has no login: anyone on your network can read these while it runs. Stop it when you're done.

## Privacy
Never commit your console's databases or a generated `data.js` that contains real stats.
