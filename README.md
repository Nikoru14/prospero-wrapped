# PS5 Wrapped

A local, offline "year in review" for jailbroken PS5 consoles. It is built from data stored on the console, so no PSN account or Sony servers are needed.

## Status
- [x] Presenter: animated story-style slideshow (`index.html` + `data.js`)
- [ ] Collector: pull SQLite databases from the console over FTP
- [ ] Analyzer: turn the databases into `data.js`

## View it
Open `index.html` in a browser. It runs from `file://` with no server or internet needed. `data.js` currently holds sample data.

Controls: tap or click the right side or press → / Space to go forward; tap the left side or press ← to go back; hold or press `P` to pause.

## data.js format
`window.WRAPPED_DATA = { year, username, totals, top_games, platinums, rarest, monthly[12], hourly[24], streak, playtime_hours }`.
Every field is optional; a slide with no data is skipped. Game `icon` values are paths to images, such as `icons/PPSA01234.png`.

## Privacy
Never commit your real console databases or a generated `data.js` that contains your real stats.
