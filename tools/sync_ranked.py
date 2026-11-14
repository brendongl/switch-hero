#!/usr/bin/env python3
"""Install every ranked Switch Hero song (added on sipnplay.cafe/admin/switch-hero) onto one console.

  sync_ranked.py --job <switchctl job id> --config <console.json> [--dry-run]

The ranked list comes from the leaderboard server (signed like the console, so
it uses that console's key). Songs already on the card (same folder name) are
skipped. Each chart is downloaded from Chorus Encore, unpacked in a scratch
folder, checked against the server's chart hash (the board key), then uploaded
with `switchctl put`. The game adds new folders on its next card check.
"""
import argparse, hashlib, hmac, json, os, re, subprocess, sys, tempfile, time, urllib.request, urllib.parse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chorus_fetch import dl, unpack  # noqa: E402

SONGS = '/switch/switch-hero/songs'


def signed_get(cfg, path):
    ts, nonce = str(int(time.time())), os.urandom(12).hex()
    msg = f"GET\n{path}\n{ts}\n{nonce}\n{hashlib.sha256(b'').hexdigest()}"
    sig = hmac.new(bytes.fromhex(cfg['key']), msg.encode(), hashlib.sha256).hexdigest()
    req = urllib.request.Request(cfg['api_base'] + path, headers={
        'X-Contest-Console': cfg['console_id'], 'X-Contest-Ts': ts, 'X-Contest-Nonce': nonce, 'X-Contest-Sig': sig})
    return json.load(urllib.request.urlopen(req, timeout=60))


def switchctl(*args, check=True):
    r = subprocess.run(['switchctl', *args], capture_output=True, text=True)
    if check and r.returncode != 0:
        raise SystemExit(f'switchctl {args[0]} failed: {r.stderr.strip() or r.stdout.strip()}')
    return r.stdout


def folder_name(s):
    return re.sub(r'[<>:"/\\|?*]', ' ', f"{s['artist']} - {s['name']} ({s.get('charter') or 'Unknown'})")[:120].strip()


def chart_hash(folder):
    for name in ('notes.mid', 'notes.chart'):  # the game's own order
        p = os.path.join(folder, name)
        if os.path.exists(p):
            return hashlib.sha256(open(p, 'rb').read()).hexdigest()
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--job', required=True)
    ap.add_argument('--config', required=True)
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args()
    cfg = json.load(open(a.config))
    songs = [s for s in signed_get(cfg, '/api/switch-hero/console/songs')['songs'] if s.get('chorusMd5')]
    listing = json.loads(switchctl('api', a.job, 'GET', '/files?path=' + urllib.parse.quote(SONGS + '/')))
    have = {e['name'] for e in listing.get('entries', []) if e.get('type') == 'dir'}
    todo = [s for s in songs if folder_name(s) not in have]
    print(f'{len(songs)} ranked Chorus charts, {len(songs) - len(todo)} already on the card, {len(todo)} to install')
    failed = 0
    with tempfile.TemporaryDirectory(prefix='sh-sync-') as tmp:
        for s in todo:
            name = folder_name(s)
            print(f'- {name}')
            if a.dry_run:
                continue
            try:
                try:
                    data = dl(s['chorusMd5'], True)   # no-video build first
                except Exception:
                    data = dl(s['chorusMd5'], False)
                out = os.path.join(tmp, name)
                unpack(data, out)
            except Exception as e:
                print(f'  download/unpack failed: {e}'); failed += 1; continue
            got = chart_hash(out)
            if got != s['chartHash']:
                print(f'  chart hash {got} does not match the board ({s["chartHash"]}); skipped'); failed += 1; continue
            for f in sorted(os.listdir(out)):
                if f.lower().startswith('video.'):
                    continue
                res = switchctl('put', a.job, os.path.join(out, f), f'{SONGS}/{name}/{f}', check=False).strip().splitlines()
                if not res or not res[-1].startswith('201'):
                    print(f'  upload of {f} failed: {res[-1] if res else "no output"}'); failed += 1; break
            else:
                print('  installed')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
