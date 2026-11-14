# Switch Hero Online Leaderboard — Spec
_Updated: 2026-11-14 · Status: built (not deployed)_

## What & why
Cafe customers playing Switch Hero (our Clone Hero-style game on the cafe Switches) can, if they choose,
save a song score to their sipnplay.cafe account by scanning a QR code on the Switch. Scores go to a good-looking
public leaderboard with a board for each song and an overall board. Nothing leaves the Switch unless the player scans.
This is a permanent leaderboard, separate from the monthly prize contest, though it reuses the contest's account-link and signed-upload system.

## Must do
1. **Opt-in sync from the results screen**: done when: Given a song just finished on Fox, when the player scans the QR shown
   beside their result and confirms on their phone, then the score appears on the song's board at sipnplay.cafe and the
   Switch shows "Saved: #N on this song" (plus their best) within ~5 s, without leaving the results screen.
2. **No scan, no upload**: done when: a player who skips or ignores the QR finishes the song, and the server has no record
   of that run. Their score is still saved locally on the Switch, the same as today.
3. **Stay signed in + log out**: done when: a player who linked stays signed in on their guitar slot, and every later
   ranked song they finish auto-saves (no prompt). Results screen and the multiplayer lobby both have a "Log out" option
   for that slot (e.g. when the guitar is handed to someone else); after it, nothing more is saved for them.
   Signed-in players are also cleared when Switch Hero closes.
4. **Multiplayer**: done when: in a 2–4 player game, each player gets their own QR and only those who scan are saved.
5. **Per-song board page**: done when: sipnplay.cafe shows a page for each song (artwork, artist, charter) with tabs for
   instrument and difficulty, top scores with name, stars, accuracy, full-combo badge and date. It must look good on phones and on the cafe TV.
6. **Overall board**: done when: an overall page ranks customers by the sum of their best score on each ranked song
   (using their best instrument and difficulty on that song), and also shows songs played, total stars and full combos.
7. **Seeded with the official Clone Hero setlists**: done when: those songs are installed on Fox, registered as ranked songs
   on the server and each has a board.
8. **Admin can add songs**: done when: an admin page lets you search Chorus (the song site the game already downloads from), click Add, and the song
   becomes ranked on the server and is installed on the consoles by the existing song-push tool.
9. **Offline safe**: done when: a scanned score that couldn't upload (Wi-Fi drop) is resent automatically once the connection is back.
10. **Tested on Fox**: done when: the whole flow above is done on real hardware (Fox) against a test server, with screenshots.

## Must never
- Upload a score, name or anything else about a run the player didn't scan for.
- Accept scores from anything that isn't one of our consoles (requests are signed per console, as in the contest).
- Mix up two different charts that have the same song name. Each board is tied to the exact chart file.
- Touch the cafe Switches (Toad, Wiifit, Wolf, Samus) or Bowser. Fox only, until you say roll out.
- Push snp-site to production without your go.

## Out of scope (for now)
- Prizes, monthly seasons (the contest system already covers these).
- Practice mode, speed-changed runs, modifiers like no-fail: these runs are never ranked.
- Songs not in the ranked list: they play as normal, but no QR is shown.

## Assumptions
- Lives on snp-site: `sipnplay.cafe/leaderboards/switch-hero` (overall) and `/leaderboards/switch-hero/<song>`. Uses the existing
  customer accounts, the `/hs` phone link page and the console keys from the contest.
- QR stays on the results screen until the player moves on.
- Boards key = chart fingerprint + instrument + difficulty. Only the player's best per board is shown.
- Staff scores show as "Name (staff)", as in the contest.
- "Official CH setlists" = the free official Clone Hero setlists on Chorus. I'll confirm the exact track list before installing.

## Open questions
- [NEEDS ANSWER] Official Clone Hero setlist: the 30 tracks ship only inside Clone Hero as encrypted .srb files and are
  not on Chorus. Which songs should seed the boards instead?
- [NEEDS ANSWER] Go-ahead to push snp-site (bridge/1571110048652984391) and roll the build out to the cafe Switches.

## Build check (2026-11-14, Fox + dev server)
1 ✅ QR → link → "SAVED #1 · first on this song · new personal best · #1 overall" on Fox's results screen.
2 ✅ No score row before the scan; leaving the results screen drops the run and closes the code on the server.
3 ✅ Signed-in runs auto-save (no QR); log out on results (orange fret) and on quit closes the session server-side;
   "saving to NAME" + LOG OUT on the difficulty screen. ⚠️ Lobby account row not seen (Fox undocked).
4 ⚠️ Multiplayer per-player QR/save built; not hardware-tested (needs a docked console + 2 controllers).
5 ✅ Per-song page · 6 ✅ Overall page (desktop + phone screenshots).
7 ❌ Blocked: see open question.
8 ✅ Admin search/add (seed script used the same add path) + tools/sync_ranked.py installed a Chorus chart on Fox
   after checking its chart hash. ⚠️ Admin page not driven while signed in.
9 ✅ Server down → "saved on the Switch" + SD pending file → uploaded ~20 s after the server came back.
10 ✅ All of the above on Fox via remote input (test autoplay hook), except multiplayer.

## Changelog
- 2026-11-14: created.
- 2026-11-14: agreed; signed-in players auto-save every song, with in-game Log out (Brendon).
- 2026-11-14: built and checked on Fox; idle sign-out after 30 min; runs on a lenient hit window or No fail are not saved.
