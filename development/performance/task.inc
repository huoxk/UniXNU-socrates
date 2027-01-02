/* fuxi WALT semantics (incl. CA_CLIENT frame-thread -> prime core, 1a15eeb + c8d6816),
 * with bounded side storage so thread_t is unchanged.
 * Scheduler callbacks must never wait or allocate. A collision drops history. */
#define SOC_SLOTS 1024
#define SOC_WI_TYPE_MASK 0xf0000000u
#define SOC_WI_TYPE_CA_CLIENT (0x3u << 28)
#define SOC_FRAME_DECAY 16u
struct soc_history {
    uint64_t tid, window, mark, frame_win;
    uint32_t sum, busy, frame_sum, frame_len;
    uint16_t hist[5], demand, frame_peak;
    uint8_t at, big;
};
static struct soc_history soc_hist[SOC_SLOTS];
static uint64_t soc_interval;
static uint64_t soc_demand[8][2];
uint32_t sheng_walt_cpu_scale[8]={280,280,280,856,856,856,856,1024};
uint32_t sheng_walt_frame_prime=1;
uint32_t sheng_walt_cpu_task_demand(unsigned cpu);
void sheng_walt_account(thread_t thread, uint64_t now);
void sheng_walt_frame(bool done, uint64_t start, uint64_t deadline, uint32_t create_flags);
static inline struct soc_history *soc_claim(uint64_t tid)
{
    struct soc_history *h=&soc_hist[tid % SOC_SLOTS];
    uint32_t expected=0;
    if(!tid || !__atomic_compare_exchange_n(&h->busy,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)) return NULL;
    return h;
}
static inline void soc_release(struct soc_history *h)
{
    __atomic_store_n(&h->busy,0,__ATOMIC_RELEASE);
}
static inline void soc_place(struct soc_history *h, int pri, uint64_t win)
{
    if(h->frame_peak && win > h->frame_win + 64u) h->frame_peak = 0;
    const bool frames = h->frame_peak != 0 && __atomic_load_n(&sheng_walt_frame_prime, __ATOMIC_RELAXED) != 0;
    const uint32_t demand = h->demand > h->frame_peak ? h->demand : h->frame_peak;
    h->big = pri >= BASEPRI_DEFAULT && (frames || demand * (h->big ? 1205u : 1078u) > 856u * 1024u);
}
static void soc_roll(struct soc_history *h,uint64_t step,int pri)
{
    unsigned u=(unsigned)((uint64_t)h->sum*1024/step);
    h->sum=0;
    if(!u) return;
    if(u>1024)u=1024;
    h->hist[h->at]=(uint16_t)u;
    h->at=(uint8_t)((h->at+1)%5);
    unsigned total=0;
    for(unsigned i=0;i<5;i++) total+=h->hist[i];
    h->demand=(uint16_t)(u>total/5?u:total/5);
    soc_place(h, pri, h->window);
}
static bool soc_big(thread_t thread)
{
    uint64_t tid=thread_tid(thread);
    struct soc_history *h=soc_claim(tid);
    if(!h)return false;
    bool big=h->tid==tid && h->big;
    soc_release(h);
    return big;
}
static void soc_track(thread_t thread,uint64_t now,unsigned cpu,bool incoming)
{
    if(!thread || cpu>=8 || (thread->state&TH_IDLE))return;
    uint64_t step=__atomic_load_n(&soc_interval,__ATOMIC_RELAXED);
    if(!step){
        nanoseconds_to_absolutetime(8000000ull,&step);
        if(!step)return;
        __atomic_store_n(&soc_interval,step,__ATOMIC_RELAXED);
    }
    uint64_t tid=thread_tid(thread);
    struct soc_history *h=soc_claim(tid);
    if(!h)return;
    if(h->tid!=tid){
        h->tid=tid;h->window=now/step;h->mark=0;h->sum=0;
        h->frame_win=0;h->frame_sum=0;h->frame_len=0;h->frame_peak=0;
        h->at=0;h->demand=0;h->big=0;
        for(unsigned i=0;i<5;i++)h->hist[i]=0;
    }
    uint64_t mark=h->mark;
    if(mark>now){soc_release(h);return;}
    h->mark=now;
    if(!incoming && mark && now>mark){
        if(now-mark>5*step) mark=now-5*step;
        uint32_t scale=__atomic_load_n(&sheng_walt_cpu_scale[cpu],__ATOMIC_RELAXED);
        while(mark<now){
            uint64_t w=mark/step,end=(w+1)*step;
            if(end>now)end=now;
            if(h->window!=w){soc_roll(h,step,thread->base_pri);h->window=w;}
            const uint32_t scaled=(uint32_t)((end-mark)*scale/1024);
            h->sum+=scaled;
            if(h->frame_len) h->frame_sum+=scaled;
            mark=end;
        }
    }
    uint64_t win=now/step;
    if(h->window!=win){soc_roll(h,step,thread->base_pri);h->window=win;}
    unsigned value=h->demand > h->frame_peak ? h->demand : h->frame_peak;
    soc_release(h);
    if(value){
        uint64_t *slot=&soc_demand[cpu][win&1];
        uint64_t packed=(win<<11)|value;
        if(__atomic_load_n(slot,__ATOMIC_RELAXED)<packed)__atomic_store_n(slot,packed,__ATOMIC_RELAXED);
    }
}
void sheng_walt_account(thread_t thread,uint64_t now)
{
    soc_track(thread,now,(unsigned)current_processor()->cpu_id,false);
}
void sheng_walt_frame(bool done, uint64_t start, uint64_t deadline, uint32_t create_flags)
{
    if((create_flags & SOC_WI_TYPE_MASK) != SOC_WI_TYPE_CA_CLIENT) return;
    thread_t self = current_thread();
    if(!self || (self->state & TH_IDLE)) return;
    const spl_t s = splsched();
    const uint64_t now = mach_absolute_time();
    uint64_t step = __atomic_load_n(&soc_interval, __ATOMIC_RELAXED);
    if(!step){
        nanoseconds_to_absolutetime(8000000ull, &step);
        if(!step){ splx(s); return; }
        __atomic_store_n(&soc_interval, step, __ATOMIC_RELAXED);
    }
    const unsigned cpu = (unsigned)current_processor()->cpu_id;
    soc_track(self, now, cpu, false);
    const uint64_t tid = thread_tid(self);
    struct soc_history *h = soc_claim(tid);
    if(!h){ splx(s); return; }
    if(h->tid == tid){
        if(h->frame_len){
            uint32_t share = (uint32_t)((uint64_t)h->frame_sum * 1024u / h->frame_len);
            if(share > 1024u) share = 1024u;
            const uint32_t peak = h->frame_peak;
            const uint32_t kept = peak - (peak + SOC_FRAME_DECAY - 1u) / SOC_FRAME_DECAY;
            h->frame_peak = (uint16_t)(share > kept ? share : kept);
            h->frame_len = 0;
        }
        if(!done && deadline > start && deadline - start < UINT32_MAX){
            h->frame_len = (uint32_t)(deadline - start);
            h->frame_sum = 0;
        }
        const uint64_t win = now / step;
        h->frame_win = win;
        if(!h->frame_peak) h->frame_peak = 1;
        soc_place(h, self->base_pri, win);
    }
    soc_release(h);
    splx(s);
}
uint32_t sheng_walt_cpu_task_demand(unsigned cpu)
{
    uint64_t step=__atomic_load_n(&soc_interval,__ATOMIC_RELAXED);
    if(!step || cpu>=8)return 0;
    uint64_t win=mach_absolute_time()/step;
    unsigned top=0;
    for(unsigned i=0;i<2;i++){
        uint64_t packed=__atomic_load_n(&soc_demand[cpu][i],__ATOMIC_RELAXED);
        unsigned value=(unsigned)(packed&2047u);
        if(win-(packed>>11)<=1 && value>top)top=value;
    }
    return top;
}
