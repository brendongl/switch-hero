import json,sys,struct,os,re,urllib.request
def post(q,n=10):
    b=json.dumps({"search":q,"per_page":n,"page":1,"instrument":"guitar","difficulty":None,"drumType":None,"drumsReviewed":False,"sort":None,"source":"api"}).encode()
    r=urllib.request.Request("https://api.enchor.us/search",b,{"content-type":"application/json","user-agent":"switch-hero-fetch"})
    return json.load(urllib.request.urlopen(r,timeout=30))
def dl(md5,video):
    u=f"https://files.enchor.us/{md5}{'_novideo' if video else ''}.sng"
    return urllib.request.urlopen(urllib.request.Request(u,headers={"user-agent":"switch-hero-fetch"}),timeout=120).read()
def unpack(d,out):
    assert d[:6]==b'SNGPKG'
    mask=d[10:26]; p=26
    p+=8; mc=struct.unpack_from('<Q',d,p)[0]; p+=8
    meta=[]
    for _ in range(mc):
        kl=struct.unpack_from('<I',d,p)[0]; p+=4; k=d[p:p+kl].decode('utf8','replace'); p+=kl
        vl=struct.unpack_from('<I',d,p)[0]; p+=4; v=d[p:p+vl].decode('utf8','replace'); p+=vl
        meta.append((k,v))
    p+=8; fc=struct.unpack_from('<Q',d,p)[0]; p+=8
    files=[]
    for _ in range(fc):
        nl=d[p]; p+=1; n=d[p:p+nl].decode(); p+=nl
        ln,off=struct.unpack_from('<QQ',d,p); p+=16; files.append((n,ln,off))
    os.makedirs(out,exist_ok=True)
    names=[]
    for n,ln,off in files:
        if n.lower().startswith('video.'): continue
        if '/' in n or '\\' in n or n.startswith('.'): raise Exception('unsafe '+n)
        b=bytearray(d[off:off+ln])
        for i in range(len(b)): b[i]^=mask[i%16]^(i&0xFF)
        open(os.path.join(out,n),'wb').write(b); names.append(n.lower())
    if 'song.ini' not in names:
        open(os.path.join(out,'song.ini'),'w').write('[song]\n'+''.join(f'{k} = {v}\n' for k,v in meta))
    return names
if __name__=='__main__':
    r=post(sys.argv[1],5)
    print(r.keys() if isinstance(r,dict) else type(r))
    for c in r['data'][:5]: print({k:c.get(k) for k in ('name','artist','charter','md5','hasVideoBackground','diff_guitar','song_length')})
