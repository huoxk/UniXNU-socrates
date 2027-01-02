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
    # Hook CoreAnimation work_interval_ctl (ops 6..8) into sheng_walt_frame (fuxi 1a15eeb + c8d6816).
    wi_obj = d_xnu / 'bsd/DEVELOPMENT/sys_work_interval.o'
    wi_info = json.loads(Path(str(wi_obj) + '.json').read_text().strip().rstrip(','))
    wi_src = Path(wi_info['file'])
    wi_text = wi_src.read_text()
    wi_text = once(wi_text, 'int\nwork_interval_ctl(', 'extern void sheng_walt_frame(bool done, uint64_t start, uint64_t deadline, uint32_t create_flags);\n\nint\nwork_interval_ctl(')
    wi_text = once(wi_text, '''\tcase 6:
\tcase 7:
\tcase 8:
\t\tif (uap->arg == USER_ADDR_NULL || uap->work_interval_id == 0) {
\t\t\treturn EINVAL;
\t\t}
\t\tbreak;''', '''\tcase 6:
\tcase 7:
\tcase 8: {
\t\tstruct {
\t\t\tuint64_t wi_id, instance_id, start, finish, deadline, complexity;
\t\t\tuint32_t create_flags, reserved32;
\t\t\tuint64_t reserved[5];
\t\t} instance;
\t\tstatic uint64_t last_instance;
\t\tif (uap->arg == USER_ADDR_NULL || uap->work_interval_id == 0 || uap->len < sizeof(instance)) {
\t\t\treturn EINVAL;
\t\t}
\t\tif ((error = copyin(uap->arg, &instance, sizeof(instance)))) {
\t\t\treturn error;
\t\t}
\t\tif (uap->operation == 6) {
\t\t\tinstance.instance_id = os_atomic_inc(&last_instance, relaxed);
\t\t\tif ((error = copyout(&instance.instance_id, uap->arg + 8, sizeof(instance.instance_id)))) {
\t\t\t\treturn error;
\t\t\t}
\t\t}
\t\tsheng_walt_frame(uap->operation == 8, instance.start, instance.deadline, instance.create_flags);
\t\tbreak;
\t}''')
    wi_mod = K / wi_src.name
    wi_mod.write_text(wi_text)
    it = iter(wi_info['arguments'])
    wi_cmd = []
    for arg in it:
        if arg in ('-o', '-MT', '-MF', '-MJ', '-MQ'): next(it)
        elif arg not in ('-MD', '-MP', '-MMD'): wi_cmd.append(str(wi_mod) if arg == str(wi_src) else arg)
    assert wi_cmd.count(str(wi_mod)) == 1 and new.count(str(wi_obj)) == 1
    run(wi_cmd + ['-iquote', str(wi_src.parent), '-o', str(K / wi_obj.name)], cwd=wi_info['directory'])
    assert b'_sheng_walt_frame' in (K / wi_obj.name).read_bytes()
    new[new.index(str(wi_obj))] = str(K / wi_obj.name)
    # Link FuxiLlcc.o (SM8550 LLCC 5 MB CPU slice, fuxi 04cc33c).
    assert (K / 'FuxiLlcc.o').is_file()
    new.append(str(K / 'FuxiLlcc.o'))
    print('PASS fuxi work_interval frame hook and FuxiLlcc.o linked', flush=True)
integrate()
