from pathlib import Path
import subprocess as sp,struct,tempfile
from perf_decode import detail,show_detail
blob=struct.pack('<18I',1,52,*range(16))
assert not detail(blob,51) and not detail(None,52)
d=detail(blob,52)
assert d['peak_khz']==4 and d['live_vblank']==12 and '10/11/12' in show_detail(d)
sp.run(['python3','test_perf.py'],check=True)
body=Path('deadline.inc').read_text().split('extern "C"')[0]
cases="""
    assert(!socTeFresh(100,0,8) && !socTeFresh(100,101,8));
    assert(socTeFresh(100,76,8) && !socTeFresh(100,75,8));
    assert(socFrameDue(100,0,8,3)==105);
    assert(socFrameDue(100,101,8,3)==105);
    assert(socFrameDue(100,75,8,3)==105);
    assert(socFrameDue(100,98,8,3)==103);
    assert(socFrameDue(100,93,8,3)<=100);
    sheng_gpu_dcvs_set_display_wake_mode(&cfg,1);
    assert(sheng_gpu_dcvs_effective_config_ex(&cfg,0,false,0,true).display_wake);
    assert(!sheng_gpu_dcvs_effective_config_ex(&cfg,0,true,0,true).display_wake);
    assert(!sheng_gpu_dcvs_effective_config_ex(&cfg,1,false,0,true).display_wake);
    assert(!sheng_gpu_dcvs_effective_config_ex(&cfg,0,false,1,true).display_wake);
"""
src=Path('test.cpp').read_text().replace('int main()',body+'int main()').replace('    ShengGpuDcvsInput',cases+'    ShengGpuDcvsInput')
with tempfile.TemporaryDirectory() as t:
    sp.run(['xcrun','clang++','-std=c++17','-xc++','-','-o',t+'/test'],input=src.encode(),check=True)
    sp.run([t+'/test'],check=True)
print('PASS deadline, power, thermal, DCVS and USB layout')
with tempfile.TemporaryDirectory() as t:
    sp.run(['xcrun','clang++','-std=c++17','test_walt.cpp','-o',t+'/test'],check=True)
    sp.run([t+'/test'],check=True)
print('PASS fuxi WALT history, per-core isolation, hispeed and frame floors')
from perf_decode import tasks,show_tasks
b=struct.pack('<14I',1,23,*range(12))
assert not tasks(b,24) and not tasks(b[:-1],23) and not tasks(None,23)
assert tasks(b,23)['task_turbo']==9 and '0/1/2' in show_tasks(tasks(b,23))
with tempfile.TemporaryDirectory() as t:
    sp.run(['xcrun','clang++','-std=c++17','-O2','test-task.cpp','-o',t+'/test'],check=True)
    sp.run([t+'/test'],check=True)
print('PASS task migration, recent demand, expiry, priority, collision and USB')
from perf_decode import epss,show_epss
b=struct.pack('<34I',1,12,*range(31),0xffffffff)
assert not epss(None,12) and not epss(b,11) and not epss(b[:-4],12)
ep=epss(b,12)
assert ep['ep_temp_mc']==-1 and ep['ep_peak_3c4']==17 and '25/26' in show_epss(ep)
with tempfile.TemporaryDirectory() as t:
    sp.run(['xcrun','clang++','-std=c++17','-O2','test-epss.cpp','-o',t+'/test'],check=True)
    sp.run([t+'/test'],check=True)
print('PASS EPSS counter wrap, vote attribution, IRQ, sustained loads, sleep and USB')
