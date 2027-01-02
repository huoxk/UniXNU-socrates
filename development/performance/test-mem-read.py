import subprocess,tempfile,struct
from perf_decode import read_memory,show_memory
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['/usr/bin/clang++','-std=c++17','-Wall','-Werror','test-mem-read.cpp','-o',tmp+'/test'],check=True)
    subprocess.run([tmp+'/test'],check=True)
def blob(sample,x,y):
    data=[1,7,3,sample,0,256,2]+[0]*8
    for f,t in [(600,x),(800,y)]:data.extend([f<<16|256,1,t&0xffffffff,t>>32])
    return struct.pack('<95I',*data,*([0]*72))
a=blob(1,2**32-1,5)
assert not read_memory(a,6) and not read_memory(a[:-1],7)
p=read_memory(a,7)
for b in [a,blob(2,1,7),blob(3,2**32-1,5)]:
    assert not read_memory(b,7,p)['mr_delta']
v=read_memory(blob(2,2**32,8),7,p)
assert v['mr_ddr_avg_mhz']==750 and '750' in show_memory(v)
print('PASS AOP bounds, GCC restore/timeout/busy, DDR delta, stale/reset and USB sequence')
def patch(b,index,x):
    buf=bytearray(b)
    struct.pack_into('<I',buf,4*index,x)
    return buf
assert read_memory(patch(a,5,0xf00b8),7)['mr_table_offset']==0xb8
bad=read_memory(patch(blob(2,2**32,8),16,0),7,p)
assert bad['mr_ddr_status']=='incomplete' and not bad['mr_delta']
assert not read_memory(blob(3,2**32,10),7,bad)['mr_delta']
assert read_memory(blob(2,2**32-1,5),7,p)['mr_ddr_status']=='unchanged'
assert read_memory(patch(a,19,600<<16|256),7)['mr_ddr_status']=='duplicate'
print('PASS 0xf00b8, zero counts, duplicate rows and unchanged AOP')
def v2(b):return patch(b,0,2)+struct.pack('<5I',4,6,5,1,35)
assert not read_memory(v2(a)[:-20],7)
d=read_memory(v2(blob(2,2**32-1,5)),7,read_memory(v2(a),7))
assert d['mr_acks']==5 and not d['mr_delta'] and '4/6/5/1' in show_memory(d)
assert read_memory(v2(blob(3,2**32,8)),7,d)['mr_ddr_avg_mhz']==750
print('PASS v2 USB, mailbox ACK independent of frequency updates')
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['/usr/bin/clang++','-std=c++17','-Wall','-Werror','test-shub.cpp','-o',tmp+'/test'],check=True)
    subprocess.run([tmp+'/test'],check=True)
packet=patch(v2(a),0,3)+struct.pack('<13I',4,536,424,3,5,300000,0,1066000,0,0,0,0,0)
for index,value in [(9,10),(12,1066100),(19,0x201)]:packet=patch(packet,index,value)
r=read_memory(packet,7)
assert r['shub_dt_matches']==[300000,1066000] and r['memnoc_plan_match_khz']==1066000
assert r['mr_other_rows']==[[0x201,1,5]] and len(r['mr_rows'])==1
assert '1066000' in show_memory(r)
assert not read_memory(packet[:-4],7)
assert 'memnoc_plan_match_khz' not in read_memory(packet,7,r)
assert 'memnoc_plan_match_khz' not in read_memory(patch(packet,12,820500),7)
assert not read_memory(patch(packet,101,200),7)['shub_plan_khz']
print('PASS SMEM 603 bounds, v3, disabled frequencies, non-DDR records, stale measurement')
