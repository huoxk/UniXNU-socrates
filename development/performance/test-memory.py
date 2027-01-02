from pathlib import Path
import os,subprocess,tempfile,struct
from perf_decode import memory_bcm,show_bcm
blob=struct.pack('<22I',1,9,*range(20))
assert not memory_bcm(blob,8) and not memory_bcm(blob[:-1],9)
assert '5/6kHz' in show_bcm(memory_bcm(blob,9))
OUT=Path.cwd()
def once(s,a,b):
    assert s.count(a)==1,a
    return s.replace(a,b)
c=Path(os.environ.get('CPUFREQ_SRC', '../../package/CpuFreqProbe.cpp')).read_text().replace('volatile uint32_t native_cpufreq_stage;', 'volatile uint32_t socPerfCpu[24];')
exec(Path('cpu_dcvs.py').read_text())
def part(a,b):return c[c.index(a):c.index(b,c.index(a))]
src='''
#include <cassert>
#include "upstream/FuxiCpuDcvs.h"
#define CF_RO_CONST
struct IOMemoryMap{};
struct QcomRscLayout{};
uint32_t socBcm[20];
'''+part('struct BcmInfo {','MemBcmState gMemBcm;')+'''
MemBcmState gMemBcm;
'''+part('uint32_t computeBcmVote(', 'void initMemBcm()')+part('uint32_t ipaMemoryVote(', 'bool sendMemBcmTier(')+'''
bool applyMemBcmTier(uint32_t tier,SocMemory cpu){
'''+part('    const bool ipa = gMemBcm.ipaRequested;', '    AppsSmmuLock tcsOwner;')+'''
    auto &m=gMemBcm;
    m.tier=tier;m.mc0Vote=mc0Vote;m.sh0Vote=sh0Vote;m.acvVote=acvVote;
    m.ipaApplied=ipa;m.applied=cpu;++m.sends;
    return true;
}
uint64_t ddrDown,llccDown,memDownNs;
bool socAuto=true,effPressure=false,gMemThermalActive=false,tsnapFresh=true,gThermalLegacy=false,brightQuiet=false;
void tick(unsigned d,unsigned l,bool framing=false,unsigned maxMemTier=2){
    unsigned memTier=gMemBcm.tier,wantTier=framing?maxMemTier:0;
    bool hasGpuRender=framing,renderFraming=framing;
    uint64_t ns=8000000,memDownHoldNs=960000000;
    fuxi_mem_request memWant={0,l,d};
#include "memory-loop.inc"
}
int main(){
    auto &m=gMemBcm;
    m.mc0=m.sh0=m.acv={1,4200000,16,0,true};
    tick(1708000,600000);
    assert(m.sends==1 && m.mc0Vote==6506 && m.sh0Vote==2285 && m.acvVote==8);
    for(int i=0;i<4;i++)tick(547000,933000);
    assert(m.applied.ddr==1708000 && m.applied.llcc==933000 && m.sends==2);
    tick(547000,933000); assert(m.applied.ddr==547000);
    tick(4224000,1066000,true);assert(m.tier==2 && m.mc0Vote==16381);
    tick(547000,300000,false,0);assert(!m.tier && !m.mc0Vote && !m.sh0Vote && !m.acvVote);
    m.ipaRequested=true;tick(547000,300000);
    assert(m.ipaApplied && m.acvVote==8);
    socAuto=false;tick(547000,300000);assert(!m.applied.ddr && m.mc0Vote && m.sh0Vote && m.acvVote);
    m.ipaRequested=false;tick(0,0);assert(!m.mc0Vote && !m.sh0Vote && !m.acvVote);
    socAuto=true;m.inFlight=true;tick(1708000,600000);assert(!m.applied.ddr);
    m.inFlight=false;tick(1708000,600000);assert(m.applied.ddr);
    gMemThermalActive=true;tick(1708000,600000);assert(!m.applied.ddr);
    assert(socPeak(4224000,32,4200000)==16383);
}
'''
with tempfile.TemporaryDirectory() as t:
    subprocess.run(['xcrun','clang++','-std=c++17','-I.','-x','c++','-','-o',t+'/test'],input=src.encode(),check=True)
    subprocess.run([t+'/test'],check=True)
print('PASS memory governor, independent holds, cap, IPA, render, sleep, busy, USB')
