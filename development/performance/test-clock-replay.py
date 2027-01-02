"""Replay the generated domain selector against the local thermal and WALT gates."""
from pathlib import Path
import os, subprocess, tempfile
OUT=Path.cwd()
def once(s,a,b):
    assert s.count(a)==1, a
    return s.replace(a,b)
c=Path(os.environ.get('CPUFREQ_SRC', '../../package/CpuFreqProbe.cpp')).read_text().replace('volatile uint32_t native_cpufreq_stage;', 'volatile uint32_t socPerfCpu[24];')
exec(Path("cpu_dcvs.py").read_text())
sel=c[c.index('            const bool waltTurbo='):c.index('            // Monotonic active thermal ceiling')]
source="""
#include "upstream/FuxiCpuDcvs.h"
#include "memlat.inc"
#include <cassert>
volatile uint32_t socMem[8],socClock[16],socPerfCpu[24];
unsigned selectRow(unsigned need,bool boostAllowed,bool socInteractive,bool tsnapFresh,unsigned effMax,bool fuxiP,unsigned primeBusy){
  const unsigned d=2,nonTurboMax=1,boostBusyMin=750;
  unsigned busy[]={0,0,primeBusy};
  struct {unsigned count, khz[2];} l={2,{748800,2956800}};
  unsigned want=effMax;
"""+sel+"""
  return want;
}
int main(){
  assert(selectRow(2956800,true,true,true,1,true,999)==1);
  assert(selectRow(2956801,true,true,true,1,true,740)==2);
  assert(selectRow(3187200,false,true,true,1,true,1000)==1);
  assert(selectRow(3187200,true,false,true,1,true,1000)==1);
  assert(selectRow(3187200,true,true,false,1,true,1000)==1);
  assert(selectRow(3187200,true,true,true,0,true,1000)==0);
  assert(selectRow(2956800,true,true,true,1,false,999)==2);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['xcrun','clang++','-std=c++17','-xc++','-','-o',tmp+'/test'],input=source.encode(),check=True)
    subprocess.run([tmp+'/test'],check=True)
print('PASS generated Turbo selector and fallback')
