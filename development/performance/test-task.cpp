#include <cstdint>
#include <cassert>
#include <cstddef>
#include "upstream/FuxiCpuDcvs.h"
struct mock_thread {uint64_t id; int state,base_pri;};
using thread_t=mock_thread*;
struct core {int cpu_id;} cp={7};
core *current_processor(){return &cp;}
uint64_t thread_tid(thread_t t){return t->id;}
enum {TH_IDLE=2,BASEPRI_DEFAULT=31};
uint64_t tick;
uint64_t mach_absolute_time(){return tick;}
void nanoseconds_to_absolutetime(uint64_t ns,uint64_t *p){*p=ns;}
#include "task.inc"
int main(){
 constexpr uint64_t win=8000000;
 mock_thread a={7,0,31},b={1031,0,31},idle={3,TH_IDLE,31},low={12,0,20};
 assert(!sheng_walt_cpu_task_demand(7));
 tick=win;
 soc_track(&a,tick,3,true);
 tick+=win; soc_track(&a,tick,3,false);
 assert(soc_big(&a) && sheng_walt_cpu_task_demand(3)==856);
 soc_track(&a,tick,7,true);
 assert(sheng_walt_cpu_task_demand(7)==856);
 assert(fuxi_walt_next_khz(2,fuxi_walt_task_khz(2,856,3187200),10,0)>2956800);
 tick+=win;sheng_walt_account(&a,tick);
 assert(sheng_walt_cpu_task_demand(7)==1024);
 tick+=win;assert(sheng_walt_cpu_task_demand(7)==1024);
 tick+=win;assert(!sheng_walt_cpu_task_demand(7));
 assert(!soc_big(&b));
 soc_track(&b,tick,7,true);
 assert(!soc_big(&a) && !soc_big(&b) && !sheng_walt_cpu_task_demand(7));
 soc_track(&idle,tick,7,true);soc_track(&idle,tick+win,7,false);
 assert(!sheng_walt_cpu_task_demand(7));
 soc_track(&low,tick,7,true);
 tick+=win;sheng_walt_account(&low,tick);
 assert(!soc_big(&low));
 assert(!sheng_walt_cpu_task_demand(8));
 auto *locked=soc_claim(low.id);
 assert(locked && !soc_claim(low.id));soc_release(locked);
 soc_track(&a,tick,7,true);
 tick+=win;sheng_walt_account(&a,tick);assert(soc_big(&a));
 sheng_walt_cpu_scale[7]=760;
 tick+=win;sheng_walt_account(&a,tick);assert(soc_big(&a));
 sheng_walt_cpu_scale[7]=700;
 tick+=win;sheng_walt_account(&a,tick);assert(!soc_big(&a));
}
