"""Summarize one boot's JSONL stream. Counts are observed USB windows only."""
import collections,json,sys
def summarize(records):
    seen=set()
    plan=[]
    gcc=collections.Counter()
    other={}
    changes=collections.Counter()
    previous=None
    ddr=collections.Counter()
    for row in records:
        if row.get('shub_plan_khz'):plan=row['shub_plan_khz']
        if previous and row['ms']<previous['ms']:raise ValueError('multiple boots')
        previous=row
        if row.get('mr_stage')!=3:continue
        n=row['mr_good']
        if n and n not in seen and row['mr_khz'] and not row['mr_gcc_error']:
            seen.add(n)
            khz=row['mr_khz']
            f=min(plan,key=lambda x:abs(x-khz),default=0)
            gcc[str(f) if f and abs(khz-f)<=1000 else 'raw_'+str(khz)]+=1
        if row['mr_ddr_error']:continue
        for index,(name,count,ticks) in enumerate(row.get('mr_other_rows',[])):
            key=f'{index}:0x{name:08x}'
            if key in other and ticks>other[key][1]:changes[key]+=1
            other[key]=(count,ticks)
        if ddr or row.get('mr_delta'):
            if not ddr:ddr['baseline']=1
            else:ddr.update(row.get('mr_delta',{}))
    ddr.pop('baseline',None)
    return dict(shub_plan_khz=plan,gcc_windows=dict(gcc.most_common()),ddr_ticks_after_first_update=ddr,other_rows=other,other_increases=changes)
if __name__=='__main__':
    with open(sys.argv[1]) as f:
        print(json.dumps(summarize(json.loads(line) for line in f if line.endswith('\n')),indent=2))
