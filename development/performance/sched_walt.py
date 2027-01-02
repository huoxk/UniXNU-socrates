def integrate():
    for name in ('sched_prim','priority'):
        obj=d_xnu/'osfmk/DEVELOPMENT'/(name+'.o')
        info=json.loads(Path(str(obj)+'.json').read_text().strip().rstrip(','))
        source=Path(info['file'])
        text=source.read_text()
        if name=='priority':
            text=once(text,'void\nthread_quantum_expire(', 'extern void sheng_walt_account(thread_t, uint64_t);\nvoid\nthread_quantum_expire(')
            text=once(text,'ast_t check_reason = AST_QUANTUM;', 'sheng_walt_account(thread, ctime);\n\tast_t check_reason = AST_QUANTUM;')
        else:
            text=once(text,'sheng_edge_gpu_render_boost, "edge-gpu-render-boost", 1','sheng_edge_gpu_render_boost, "edge-gpu-render-boost", 2')
            text=text.replace('if (!sheng_edge_gpu_render_boost','if (sheng_edge_gpu_render_boost != 1')
            key='static inline uint32_t\nsheng_sched_thread_prime_role('
            text=once(text,key,(OUT/'task.inc').read_text()+'\n'+key)
            key='if (sheng_edge_gpu_render_boost &&'
            text=once(text,key,'if (sheng_edge_gpu_render_boost == 2) return soc_big(thread) ? 3u : 0u;\n\t'+key)
            key='sheng_sched_update_prime_cpu_role(processor_t processor, thread_t thread)\n{'
            text=once(text,key,key+"""
    if (processor && processor==current_processor() && current_thread()) {
        uint64_t stamp=mach_absolute_time();
        sheng_walt_account(current_thread(),stamp);
        if(thread!=current_thread())soc_track(thread,stamp,(unsigned)processor->cpu_id,true);
    }""")
            key='sheng_sched_clear_prime_cpu_role(processor_t processor)\n{'
            text=once(text,key,key+'\n    if(processor && processor==current_processor() && current_thread())sheng_walt_account(current_thread(),mach_absolute_time());')
        modified=K/source.name
        modified.write_text(text)
        it=iter(info['arguments'])
        cmd=[]
        for arg in it:
            if arg in ('-o','-MT','-MF','-MJ','-MQ'):next(it)
            elif arg not in ('-MD','-MP','-MMD'):cmd.append(str(modified) if arg==str(source) else arg)
        assert cmd.count(str(modified))==1 and new.count(str(obj))==1
        run(cmd+['-iquote',str(source.parent),'-o',str(K/obj.name)],cwd=info['directory'])
        assert b'_sheng_walt_account' in (K/obj.name).read_bytes()
        new[new.index(str(obj))]=str(K/obj.name)
        print('PASS demand scheduler',name,flush=True)
integrate()
