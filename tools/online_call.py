#!/usr/bin/env python3
"""Sign a request like a console: online_call.py CONFIG METHOD PATH [JSON_BODY]"""
import hashlib, hmac, json, os, sys, time, urllib.request, urllib.error
cfg = json.load(open(sys.argv[1])); method, path = sys.argv[2], sys.argv[3]
body = sys.argv[4] if len(sys.argv) > 4 else ('' if method == 'GET' else '{}')
ts, nonce = str(int(time.time())), os.urandom(12).hex()
msg = f"{method}\n{path}\n{ts}\n{nonce}\n{hashlib.sha256(body.encode()).hexdigest()}"
sig = hmac.new(bytes.fromhex(cfg['key']), msg.encode(), hashlib.sha256).hexdigest()
req = urllib.request.Request(cfg['api_base'] + path, data=body.encode() if method != 'GET' else None, method=method,
    headers={'Content-Type': 'application/json', 'X-Contest-Console': cfg['console_id'], 'X-Contest-Ts': ts,
             'X-Contest-Nonce': nonce, 'X-Contest-Sig': sig})
try:
    r = urllib.request.urlopen(req, timeout=60); print(r.status, r.read().decode())
except urllib.error.HTTPError as e:
    print(e.code, e.read().decode())
