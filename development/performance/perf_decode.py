import struct
MHZ=(0,220,295,348,401,475,550,615,680)
def decode(blob):
    if not isinstance(blob,bytes) or len(blob)!=208:raise ValueError('expected 208-byte SocratesPerfV1')
    a=struct.unpack('<52I',blob)
    if a[0]!=1:raise ValueError('unsupported performance record')
    return dict(version=a[0],seq=a[1],ms=a[2],turbo=a[3],turbo_khz=a[4:7],vote_active=a[7:10],
        vote_samples=a[10:13],state_khz=a[13:16],turbo_samples=a[16:19],
        armed=a[19],fired=a[20],windows=a[21],target_level=a[22],window_pm=a[23],
        deadline_up=a[24],deadline_fail=a[25],timer_ready=a[26],
        dcvs=a[27],level=a[28],changes=a[29],failed=a[30],busy_pm=a[31],
        owned=a[32],io_proof=a[33],coherent_skips=a[34:38],layers=a[38:42],
        hints=a[42],early=a[43],boost_decisions=a[44],warm=a[45],cooling=a[46],
        validate=a[47],upper=a[48],multi=a[49],reject=a[50],route=a[51])
def render(d,old=None):
    if old and old['seq']==d['seq'] and old['ms']==d['ms']:
        return f"#{d['seq']} 快照未更新，可能已熄屏"
    delta=''
    if old:
        def diff(k):
            a,b=d[k],old[k]
            if isinstance(a,tuple):
                return '/'.join(str((x-y)&0xffffffff) for x,y in zip(a,b))
            return str((a-b)&0xffffffff)
        delta=(f"\n近 {diff('ms')}ms 增量 CPU 达标={diff('turbo_samples')} GPU 调频={diff('changes')} "
               f"截止触发/升档={diff('fired')}/{diff('deadline_up')} DPU 1/2/3/4层={diff('layers')}")
    def fmt(k):return '/'.join(map(str,d[k]))
    def freq(k):return MHZ[d[k]] if d[k]<len(MHZ) else '?'
    return (f"#{d['seq']} {d['ms']}ms CPU Turbo={d['turbo']} 小/中/大核 目标kHz={fmt('turbo_khz')} 当前kHz={fmt('state_khz')} "
            f"Turbo投票采样={fmt('vote_samples')} 达标采样={fmt('turbo_samples')}\n"
            f"GPU DCVS={d['dcvs']} 投票={freq('level')}MHz 负载={d['busy_pm']/10:.1f}% "
            f"调频成功/失败={d['changes']}/{d['failed']} 窗口={d['windows']} 负载目标={freq('target_level')}MHz\n"
            f"帧计时器={d['timer_ready']} 等待/设定/触发={d['hints']}/{d['armed']}/{d['fired']} "
            f"截止提频成功/失败={d['deadline_up']}/{d['deadline_fail']} 温控窗口={d['warm']}/{d['cooling']}\n"
            f"一致性 开关/硬件验证={d['owned']}/{d['io_proof']} 省略缓存维护={fmt('coherent_skips')} "
            f"DPU 1/2/3/4层成功提交={fmt('layers')} 多层校验={d['multi']} 校验拒绝={d['reject']}"+delta)

def detail(blob,seq):
    if blob is None:return {}
    if not isinstance(blob,bytes) or len(blob)!=72:raise ValueError('invalid performance detail')
    version,stamp,*values=struct.unpack('<18I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip("prime_idx prime_reg vote_ok vote_mismatch peak_khz turbo_hits shared_cap admitted no_timer gated no_vblank stale_vblank live_vblank cancelled immediate reused_te".split(),values))

def show_detail(d):
    if 'prime_idx' not in d:return ''
    return ("\n超大核 目标/回读档={prime_idx}/{prime_reg} 一致/不符={vote_ok}/{vote_mismatch} "
            "后续峰值={peak_khz}kHz 达标={turbo_hits} 中核短时限频窗口={shared_cap} 准入={admitted}"
            "\n帧等待 无计时器/策略拦截={no_timer}/{gated} VBlank 缺失/过期/有效={no_vblank}/{stale_vblank}/{live_vblank} "
            "其中复用={reused_te} 提前结束={cancelled} 立即到期={immediate}").format(**d)

def vblank(blob,seq):
    if blob is None:return {}
    if not isinstance(blob,bytes) or len(blob)!=56:raise ValueError('invalid VBlank record')
    version,stamp,*values=struct.unpack('<14I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip("vb_stage vb_attach vb_registered vb_wanted vb_mask mdss_irq te_irq te_us te_fast vb_fault mdss_other mdp_other".split(),values))
def show_vblank(d):
    if 'vb_stage' not in d:return ''
    return ("\nVBlank 阶段/挂接返回/注册={vb_stage}/{vb_attach}/{vb_registered} 请求/使能掩码={vb_wanted}/{vb_mask} "
            "MDSS/TE={mdss_irq}/{te_irq} 间隔={te_us}us 过快/故障={te_fast}/{vb_fault} 其他={mdss_other}/{mdp_other}").format(**d)

def memlat(blob,seq):
    if not blob or len(blob)!=40:return {}
    version,stamp,*values=struct.unpack('<10I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip('prime_need walt_turbo l3_need llcc_need ddr_need l3_changed l3_windows l3_target'.split(),values))

def show_memlat(d):
    if 'prime_need' not in d:return ''
    return ('\n超大核需求={prime_need}kHz WALT满足Turbo条件={walt_turbo} L3需求/目标={l3_need}/{l3_target}kHz '
            'L3不同于旧策略/参与窗口={l3_changed}/{l3_windows} LLCC/DDR建议={llcc_need}/{ddr_need}kHz').format(**d)

def rail(blob,seq):
    if not blob or len(blob)!=56:return {}
    version,stamp,*values=struct.unpack('<14I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip('l3_vote_khz l3_index l3_below_top l3_pending_down prime_hits_all prime_normal prime_below prime_peak_all gold_quiet lmh_pending prime_requested fuxi_p'.split(),values))

def show_rail(d):
    if not d:return ''
    return ('\nL3投票={l3_vote_khz}kHz 档位={l3_index} 非最高档/等待降档={l3_below_top}/{l3_pending_down} '
            'Turbo命中/普通上限/低于上限={prime_hits_all}/{prime_normal}/{prime_below} 峰值={prime_peak_all}kHz '
            '中核无高负载={gold_quiet} LMh待处理={lmh_pending} 请求={prime_requested} fuxi策略={fuxi_p}').format(**d)

def clocks(blob,seq):
    if not blob or len(blob)!=72:return {}
    version,stamp,*values=struct.unpack('<18I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip('l3_raw l3_candidate_khz l3_prev_vote l3_valid l3_invalid l3_diff l3_min_candidate l3_max_candidate prime_cycles_khz prime_cycles_valid prime_cycles_peak prime_above_normal gold_reserve busy_only_skips reserve_samples reserve_hits'.split(),values))

def show_clocks(d):
    if not d:return ''
    candidate=str(d['l3_candidate_khz'])+'kHz' if d['l3_candidate_khz'] else '不可判定'
    return ('\nL3候选状态='+candidate+' raw={l3_raw:#x} 同窗投票={l3_prev_vote}kHz 匹配表/无效/异于投票={l3_valid}/{l3_invalid}/{l3_diff} 候选范围={l3_min_candidate}–{l3_max_candidate}kHz'
            '\n超大核周期均值={prime_cycles_khz}kHz Turbo窗口有效/峰值kHz/超过普通上限={prime_cycles_valid}/{prime_cycles_peak}/{prime_above_normal} '
            '中核让出/跳过仅忙碌触发={gold_reserve}/{busy_only_skips} 实验窗口/命中={reserve_samples}/{reserve_hits}').format(**d)

def tasks(blob,seq):
    if not blob or len(blob)!=56:return {}
    version,stamp,*values=struct.unpack('<14I',blob)
    if version!=1 or stamp!=seq:return {}
    return dict(zip('tasks_e tasks_gold tasks_prime raise_e raise_gold raise_prime max_e max_gold max_prime task_turbo quiet_requests last_prime_task'.split(),values))

def show_tasks(d):
    if not d:return ''
    return ('\n线程需求窗口={tasks_e}/{tasks_gold}/{tasks_prime} 抬高需求={raise_e}/{raise_gold}/{raise_prime} '
            '峰值={max_e}/{max_gold}/{max_prime} 仅线程触发Turbo={task_turbo} 中核较闲时请求={quiet_requests} 最近超大核非零需求={last_prime_task}').format(**d)

EPSS_FIELDS = ('normal_idx boost_idx normal_row boost_row normal_mv boost_mv dcvs_ctrl '
               'cycles_3c4 cycles_3c8 irq_other turbo_windows perf_reg domain_raw irq_raw '
               'irq_turbo reg_mismatch valid_3c4 peak_3c4 bad_3c4 peak_3c8 disagree above_normal '
               'state_peak longest_us sustained sustained_state sustained_cycles sustained_irq '
               'gold_light light_state light_cycles temp_mc').split()
def epss(blob,seq):
    if not blob or len(blob)!=136:return {}
    version,stamp,*values=struct.unpack('<34I',blob)
    if version!=1 or stamp!=seq:return {}
    d={'ep_'+k:v for k,v in zip(EPSS_FIELDS,values,strict=True)}
    if d['ep_temp_mc']>=2**31:d['ep_temp_mc']-=2**32
    return d

def show_epss(d):
    if not d:return ''
    return ('\nEPSS 普通/Turbo档={ep_normal_idx}/{ep_boost_idx} 表项={ep_normal_row:#x}/{ep_boost_row:#x} 表内电压mV={ep_normal_mv}/{ep_boost_mv} 控制={ep_dcvs_ctrl:#x}'
            '\nTurbo窗口={ep_turbo_windows} 回读不符={ep_reg_mismatch} 请求/状态/IRQ={ep_perf_reg:#x}/{ep_domain_raw:#x}/{ep_irq_raw:#x} 限频位置位窗口={ep_irq_turbo} 最近温度m°C={ep_temp_mc}'
            '\n3c4/3c8峰值kHz={ep_peak_3c4}/{ep_peak_3c8} 差异窗口={ep_disagree} 3c4有效/无效={ep_valid_3c4}/{ep_bad_3c4} 超普通上限={ep_above_normal}'
            '\n最长连续请求µs={ep_longest_us} 持续高载窗口/限频位={ep_sustained}/{ep_sustained_irq} 状态/周期峰值kHz={ep_sustained_state}/{ep_sustained_cycles} 中核低载窗口={ep_gold_light} 对应峰值={ep_light_state}/{ep_light_cycles}').format(**d)

BCM_FIELDS='valid dynamic windows target_ddr target_llcc applied_ddr applied_llcc mc0 sh0 acv tier cap ipa sends fails changes merged pending mc0_unit sh0_unit'.split()
def memory_bcm(blob,seq):
    if not blob or len(blob)!=88:return {}
    version,stamp,*values=struct.unpack('<22I',blob)
    if version!=1 or stamp!=seq:return {}
    return {'bcm_'+k:v for k,v in zip(BCM_FIELDS,values,strict=True)}
def show_bcm(d):
    if not d:return ''
    return ('\nBCM 就绪/动态/窗口={bcm_valid}/{bcm_dynamic}/{bcm_windows} DDR/LLCC目标={bcm_target_ddr}/{bcm_target_llcc}kHz'
            ' 已合并请求={bcm_applied_ddr}/{bcm_applied_llcc}kHz MC0/SH0/ACV={bcm_mc0}/{bcm_sh0}/{bcm_acv}'
            ' 档/上限/IPA={bcm_tier}/{bcm_cap}/{bcm_ipa} 完成/失败/变档/合并/在途={bcm_sends}/{bcm_fails}/{bcm_changes}/{bcm_merged}/{bcm_pending}').format(**d)

def read_memory(blob,seq,prev=None):
    if not blob or len(blob) not in (380,400,452):return {}
    ver,stamp,*v=struct.unpack_from('<95I',blob)
    if (ver,len(blob)) not in ((1,380),(2,400),(3,452)) or stamp!=seq or v[4]>20:return {}
    keys='stage samples ddr_error offset count gcc_error tries good short full khz min max'.split()
    d={'mr_'+k:x for k,x in zip(keys,v[:13],strict=True)}
    if ver>=2:
        d.update(zip(('mr_sync_state','mr_attempts','mr_acks','mr_busy','mr_last_request'),struct.unpack_from('<5I',blob,380),strict=True))
    if ver==3:
        status,size,off,n,mask,*freqs=struct.unpack_from('<13I',blob,400)
        d.update(shub_status=status,shub_bytes=size,shub_offset=off,shub_plan_khz=[])
        if status==4 and off in (0x1a8,0x1f8) and size>=off+68 and 2<=n<=8 and 0<mask<1<<n:
            plan=[f for i,f in enumerate(freqs) if mask&(1<<i)]
            if len(plan)>=2 and sorted(set(plan))==plan and all(10000<=f<=3000000 for f in plan):
                d['shub_plan_khz']=plan
                dt=(300000,466000,600000,806000,933000,1066000)
                d['shub_dt_matches']=[f for f in plan if min(abs(t-f) for t in dt)<=1000]
                if v[0]==3 and not v[5] and v[7] and v[10] and (not prev or v[7]>prev.get('mr_good',0)):
                    f=min(plan,key=lambda f:abs(v[10]-f))
                    if abs(v[10]-f)<=1000:d['memnoc_plan_match_khz']=f
    d['mr_other_rows']=[]
    d['mr_rows']=rows={}
    d['mr_delta']=delta={}
    d['mr_ddr_status']='error' if v[2] else 'inactive'
    if v[2] or v[0]!=3:return d
    d['mr_table_offset']=(0xc3f0000|v[3])-0xc3f0000
    d['mr_ddr_status']='no_frequency_rows'
    for i in range(13,13+4*v[4],4):
        name,count,low,high=v[i:i+4]
        if ((name>>8)&255)!=1 or not (0<name>>16<=10000):
            d['mr_other_rows'].append([name,count,low+(high<<32)])
            continue
        if name in rows:
            d['mr_ddr_status']='duplicate'
            return d
        rows[name]=(count,low+(high<<32))
    if not rows:return d
    if any(not count for count,_ in rows.values()):
        d['mr_ddr_status']='incomplete'
        return d
    d['mr_ddr_status']='baseline'
    if not prev or prev.get('mr_ddr_status') not in ('baseline','unchanged','updated') or prev.get('mr_stage')!=3 or v[1]<=prev['mr_samples'] or prev['mr_offset']!=v[3]:return d
    old=prev['mr_rows']
    if old.keys()!=rows.keys():return d
    if any(count<old[k][0] or ticks<old[k][1] for k,(count,ticks) in rows.items()):return d
    for k,(_,ticks) in rows.items():
        diff=ticks-old[k][1]
        if diff and rows[k][0]:delta[k>>16]=delta.get(k>>16,0)+diff
    d['mr_ddr_status']='updated' if delta else 'unchanged'
    if delta:d['mr_ddr_avg_mhz']=round(sum(f*t for f,t in delta.items())/sum(delta.values()),2)
    return d

def show_memory(d):
    if not d:return ''
    sync=' QMP状态/请求/应答/忙={mr_sync_state}/{mr_attempts}/{mr_acks}/{mr_busy}'.format(**d) if 'mr_sync_state' in d else ''
    if 'shub_status' in d:
        sync+=f" SHUB表状态={d['shub_status']} 匹配档kHz={d.get('memnoc_plan_match_khz','-')}"
    return sync+('\n采集阶段={mr_stage} 样本={mr_samples} DDR状态={mr_ddr_status} DDR错误={mr_ddr_error} GCC错误={mr_gcc_error}'
            ' MEMNOC最近窗口/最低/最高 kHz={mr_khz}/{mr_min}/{mr_max} 成功/尝试={mr_good}/{mr_tries}').format(**d)+(
            ' DDR新增驻留 MHz→ticks='+str(d['mr_delta'])+' 加权MHz='+str(d['mr_ddr_avg_mhz']) if d['mr_delta'] else ' DDR无新增有效驻留')
