"""Materialize the pinned build inputs from three local Git clones."""
from pathlib import Path
import hashlib,json,subprocess,sys
base=Path(__file__).resolve().parent
def read(repo,rev,path):
    return subprocess.check_output(['git','-C',repo,'show',rev+':'+path])
def prepare(fuxi,gop,dsi):
    f='a2ae5f28de703db93ce8814cf8e02590a8b55b02'
    d='ed67acb2daeb04d68a715a3e8808b5067f7b938e'
    g='2c5dcf4456e79a0292a61dfd6753eab5c3b02303'
    request=json.loads(read(fuxi,f,'scripts/legacy-display-24A446-v57ap.json'))['request']
    files={'FuxiCpuDcvs.h':read(fuxi,f,'package/FuxiCpuDcvs.h'),
           'QcomDpu9CmdVblank.c':read(dsi,d,'src/QcomDpu9CmdVblank.c'),
           'QcomDpu9CmdVblank.h':read(dsi,d,'include/QcomDpu9CmdVblank.h'),
           'abi.json':(json.dumps(request,indent=2)+'\n').encode(),
           'fence.inc':b''.join(read(gop,g,'NativeLegacyDisplay.cpp').splitlines(True)[1231:1240])}
    hashes={name:sha for sha,name in (line.split() for line in (base/'inputs.sha256').read_text().splitlines())}
    for name,data in files.items():
        if hashlib.sha256(data).hexdigest()!=hashes['upstream/'+name]:raise ValueError(name)
    (base/'upstream').mkdir(exist_ok=True)
    for name,data in files.items():(base/'upstream'/name).write_bytes(data)
if __name__=='__main__':prepare(*sys.argv[1:])
