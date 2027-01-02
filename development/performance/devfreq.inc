#define SHENG_GPU_POLL_NS 50000000ull
enum { SHENG_GPU_UP_THRESHOLD = 50, SHENG_GPU_DOWN_DIFFERENTIAL = 10 };
typedef struct {
    uint64_t busy_ns, ns;       /* since the last decision */
    uint32_t busy_pm;           /* the load it was made on, per mille */
} ShengGpuDevfreq;

static inline unsigned sheng_gpu_devfreq_update(ShengGpuDevfreq *d, unsigned cur, uint64_t ns, uint64_t busy_ns)
{
    d->ns += ns;
    d->busy_ns += busy_ns;
    if (d->ns < SHENG_GPU_POLL_NS) return cur;
    const uint64_t busy = d->busy_ns / 1000u, total = d->ns / 1000u;
    const uint64_t target = total * (SHENG_GPU_UP_THRESHOLD - SHENG_GPU_DOWN_DIFFERENTIAL / 2);
    d->busy_ns = d->ns = 0u;
    d->busy_pm = (uint32_t)(busy * 1000u / total);
    if (busy * 100u > total * SHENG_GPU_UP_THRESHOLD) return SHENG_GPU_TOP;
    if (busy * 100u > total * (SHENG_GPU_UP_THRESHOLD - SHENG_GPU_DOWN_DIFFERENTIAL)) return cur;
    return sheng_gpu_level_for((busy * sheng_gpu_mhz[cur] * 100u + target - 1u) / target);
}
