static inline unsigned socL3Index(const uint32_t *lut,unsigned maxAt,uint32_t need,bool touch) {
    if(touch && need<FUXI_TOUCH_L3_KHZ) need=FUXI_TOUCH_L3_KHZ;
    unsigned i=0;
    while(i<maxAt && lut[i]<need) ++i;
    return i;
}
static inline bool socTurboDemand(uint32_t need,uint32_t normal,bool allowed,bool interactive) {
    return interactive && allowed && need>normal;
}
static inline bool socUseL3(bool awakeAuto,bool minPolicy,bool quiet,bool thermal) {
    return awakeAuto && !minPolicy && !quiet && !thermal;
}
static inline unsigned socFuxiFloor(unsigned d,bool touch,bool waking) {
    unsigned floor=fuxi_walt_min_khz[d];
    if(touch && floor<fuxi_touch_khz[d])floor=fuxi_touch_khz[d];
    if(waking && floor<fuxi_wake_khz[d])floor=fuxi_wake_khz[d];
    return floor;
}
static inline unsigned socL3Candidate(unsigned raw,const uint32_t *lut,unsigned n) {
    const unsigned k=(raw&255u)*19200u;
    for(unsigned i=0;i<n;++i) if(k && k==lut[i]) return k;
    return 0;
}
static inline unsigned socCycleRate(uint32_t cycles,uint64_t ns,unsigned maxKHz){
    if(ns<1000000ull || ns>50000000ull) return 0;
    const uint64_t rate=uint64_t(cycles)*1000000ull/ns;
    return rate<=maxKHz+19200u ? unsigned(rate):0;
}
static inline bool socReserveGold(unsigned busyGold,unsigned busyPrime,unsigned hot,
                                  bool interactive,uint64_t elapsed) {
    return interactive && busyGold<650u && busyPrime>=800u && !hot && elapsed<48000000ull;
}
