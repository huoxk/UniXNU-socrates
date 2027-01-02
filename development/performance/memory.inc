// fuxi a2ae5f28 CpuFreqProbe.cpp + FuxiIcc.cpp. Peak only. DDR and LLCC
// ports are 4 and 16 bytes. In each path the port width cancels at the BCM.
struct SocMemory { uint32_t ddr, llcc; };
static inline uint32_t socPeak(uint32_t khz,uint32_t width,uint32_t unit) {
    if (!khz || !width || !unit) return 0;
    uint64_t v=uint64_t(khz)*width*1000u/unit;
    return v>16383 ? 16383 : (v ? uint32_t(v) : 1);
}
static inline uint32_t socHold(uint32_t want,uint32_t old,uint64_t &elapsed,uint64_t ns,bool enable) {
    if (!enable || want>=old) {elapsed=0; return enable?want:0;}
    elapsed+=ns;
    if(elapsed<FUXI_MEM_DOWN_HOLD_NS) return old;
    elapsed=0;
    return want;
}
static inline bool socChanged(SocMemory a,SocMemory b){
    return a.ddr!=b.ddr || a.llcc!=b.llcc;
}
