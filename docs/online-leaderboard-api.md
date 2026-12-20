# Switch Hero online leaderboard — console ⇄ snp-site contract

Product spec: `SPEC.md` (repo root). Server lives in snp-site, game client in `src/online.cpp`.

## Auth
Every console request is signed exactly like the high score contest (snp-site `lib/contest/console-auth.ts`):
headers `X-Contest-Console`, `X-Contest-Ts`, `X-Contest-Nonce`, `X-Contest-Sig` =
hex HMAC-SHA256(key, `METHOD\nPATH?QUERY\nTS\nNONCE\nsha256hex(body)`). Same `contest_consoles` table and keys;
config on the Switch: `sdmc:/switch/snp-contest/console.json` `{api_base, console_id, key}`.
Every response carries `serverTime` (unix s).

## Chart fingerprint (`chartHash`)
Lower-case hex SHA-256 of the raw bytes of the song's chart file: `notes.mid` if the folder has one, else
`notes.chart` (same precedence the game uses when loading). Board key = chartHash + instrument + difficulty.

Instrument strings = the game's track instrument names (`guitar`, `bass`, `rhythm`, `keys`, `guitarcoop`, `drums` …;
treat as opaque `^[a-z0-9_]{1,24}$`). Difficulty 0 easy, 1 medium, 2 hard, 3 expert.

## Console endpoints (base `/api/switch-hero/console`)

### POST /session  `{slot: 1-4}`
→ `{sessionId, code, linkUrl, expiresIn, serverTime}`; `linkUrl` = `${CONTEST_LINK_BASE_URL}/hs/<code>` (shared link page).
Code must be scanned within 10 min (console asks for a new one after).

### GET /session/:id
→ `{status: "pending"|"linked"|"expired"|"signed_out", displayName?}`. Only the console that created it may read it.

### POST /session/:id/logout  `{}`
→ `{ok: true}`. After this the session can post nothing. Idempotent.

A linked session stays valid for any number of scores until logout or 12 h without activity
(then `status` = `expired`, score → 409 `session_expired`).

### GET /songs
→ `{songs: [{chartHash, slug, name, artist}]}`: active ranked charts. The console caches this to decide whether to
offer the QR at all.

### POST /score
```
{ sessionId, runId, chartHash, instrument, difficulty, score, stars (0-5), accuracy (0-100 int),
  fullCombo, notesHit, notesTotal, perfect, great, good, maxStreak, durationMs, players (1-4), hitWindow (0 strict,1 normal),
  finishedAt (unix s, console clock corrected by serverTime) }
```
→ 200 `{ songName, displayName, rank, personalBest, newBest, overallRank, boardSize }`
  - `rank` = player's position on this chart+instrument+difficulty board (by personal best), `boardSize` = players on it.
  - duplicate `runId` returns the original result (offline queue resends safely).
A run whose `finishedAt` is before the session's logout (+60 s grace) is still accepted after logout (offline queue).
`finishedAt` older than 7 days or >5 min in the future → 400.
→ 404 `unranked_song` · 409 `session_signed_out` | `session_expired` | `not_linked` · 400 `bad_request`.
Implausible runs (notesHit > notesTotal, accuracy not ≈ notesHit/notesTotal, score above a per-note ceiling) are stored
`flagged` and kept off the boards.

From 0.7.0 the three timing counts must be non-negative integers adding up to
notesHit. The site accepts older submissions omitting all three. Misses equal
notesTotal minus notesHit. Count each player’s best approved positive score
once per song. Restrict seasonal sums to the selected 24 songs and season dates.

## Launch and manual refresh

A signed GET to `/api/switch-hero/console/sync` returns version 1, scoring "best-sum", serverTime,
charts (active SHA-256 IDs), records (chartHash, instrument, difficulty, score),
overall (top ten) and season. An active season supplies name, 24 chart hashes
and its top ten in board. The season field is null otherwise. Player summaries
contain public displayName, rank, total raw score and songsPlayed.

The worker retries the consented queue first. Network failures, unsigned error
pages, authorization issues and rate limits retain submissions for retry. The
game keeps the last valid snapshot in online/standings.json for offline display.
Green on Scores / Sync requests a fresh snapshot and coalesces overlapping requests.
The regular one-minute queue retry and background ranked-list refresh remain.
Category filters and music files are independent of this endpoint.

## Never
- The console only creates a session when the player is shown a QR, and only posts a score for a linked session.
  Unscanned runs never reach the server.
