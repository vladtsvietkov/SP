#!/usr/bin/env python3
"""Independent native task/tick/DHT trace and UART clock audit for DewWindow."""
import argparse,csv,json,re,hashlib
from pathlib import Path
from itertools import groupby
from analyze_lab3 import vcd,pulses,stats
from uart_timing_lab3 import decode

p=argparse.ArgumentParser(description=__doc__);p.add_argument('directory',type=Path);p.add_argument('--end-ms',type=int);a=p.parse_args();root=a.directory
cfg=json.loads((root/'inputs.json').read_text());full_end,primary=vcd(root/'raw.vcd',cfg['capture']);end=min(full_end,a.end_ms*1000000) if a.end_ms else full_end
rows=decode(primary['uart_tx'],1e9/cfg.get('expected_baud',115200)) if 'uart_tx' in primary else [];clocks=[]
for first,last,line in rows:
 if first>end or not line.startswith('CLOCK '):continue
 d={k:int(v) for k,v in re.findall(r'\b(\w+)=(-?\d+)',line)}
 if 'ms' in d:clocks.append({'vcd_ms':first/1e6,'mcu_ms':d['ms'],'offset_ms':d['ms']-first/1e6})
fitrows=[r for r in clocks if r['vcd_ms']>=5000];fit={}
if len(fitrows)>1:
 x=sum(r['vcd_ms'] for r in fitrows)/len(fitrows);y=sum(r['mcu_ms'] for r in fitrows)/len(fitrows)
 slope=sum((r['vcd_ms']-x)*(r['mcu_ms']-y) for r in fitrows)/sum((r['vcd_ms']-x)**2 for r in fitrows);offset=y-slope*x
 fit={'mcu_ms_per_vcd_ms':slope,'intercept_ms':offset,'n':len(fitrows),'residual_ms':stats([r['mcu_ms']-(slope*r['vcd_ms']+offset) for r in fitrows]),'limitation':'Includes timestamp-to-TX queue delay; independent native intervals remain authoritative.'}
out={'primary_sha256':hashlib.sha256((root/'raw.vcd').read_bytes()).hexdigest(),'primary_end_ms':full_end/1e6,'window_end_ms':end/1e6,'clock_samples':clocks,'clock_fit':fit}
os_path=root/'raw-os.vcd' if (root/'raw-os.vcd').exists() else root/'raw.vcd'
os_mapping=cfg.get('os_capture',cfg['capture'])
signals=primary
if 'task0' in os_mapping.values():
 os_end,signals=vcd(os_path,os_mapping);limit=min(end,os_end)
 tick=[(b-a)/1000 for a,b in pulses(signals['tick']) if b<=limit];rises=[t for t,l in signals['tick'] if l and t<=limit]
 out.update(os_sha256=hashlib.sha256(os_path.read_bytes()).hexdigest(),os_end_ms=os_end/1e6,os_common_window_ms=limit/1e6,tick_us=stats(tick),tick_period_us=stats([(b-a)/1000 for a,b in zip(rises,rises[1:])]),tick_share=sum(tick)*1000/limit if limit else 0)
 transitions=sorted(((t,i,l) for i in range(3) for t,l in signals['task'+str(i)] if t<=limit),key=lambda r:r[0]);level=[0,0,0];last=0;intervals=[];duration=[0]*8
 for t,group in groupby(transitions,key=lambda r:r[0]):
  ident=sum(v<<i for i,v in enumerate(level));duration[ident]+=t-last
  if t>last:intervals.append((last,t,ident))
  for _,i,l in group:level[i]=l
  last=t
 ident=sum(v<<i for i,v in enumerate(level));duration[ident]+=limit-last
 if limit>last:intervals.append((last,limit,ident))
 names=cfg.get('task_tag_names',['ntc','bmp','dht','app','sd','IDLE','diagnostic/other','unknown'])
 out['task_tag_time']=[{'tag':i,'name':names[i],'us':t/1000,'share':t/limit if limit else 0} for i,t in enumerate(duration)]
 out['task_tag_limitation']='Time between switch tags includes interrupts and scheduler; it overlaps tick ISR time.'
 with (root/'task-timeline.csv').open('w') as f:
  writer=csv.writer(f);writer.writerow(['start_ms','end_ms','tag','task'])
  writer.writerows((x/1e6,y/1e6,i,names[i]) for x,y,i in intervals)
# A native DHT22 frame has an 80 us response high then forty data highs.
e=signals.get('dht',[]);frames=[]
for i in range(len(e)-1):
 if e[i][1]!=0 or e[i+1][1]!=1 or not 1e6<e[i+1][0]-e[i][0]<3e6:continue
 high=[]
 for j in range(i+2,min(i+85,len(e)-1)):
  if e[j][1] and not e[j+1][1]:high.append((e[j+1][0]-e[j][0])/1000)
  if len(high)==41:break
 if len(high)!=41:continue
 bits=[int(v>50) for v in high[1:]];data=[sum(bits[k+j]<<(7-j) for j in range(8)) for k in range(0,40,8)]
 frames.append({'start_ms':e[i][0]/1e6,'bytes':data,'checksum_ok':sum(data[:4])%256==data[4]})
out['dht_wire']={'n':len(frames),'checksum_valid':sum(f['checksum_ok'] for f in frames),'frames':frames}
(root/'os-capture.result.json').write_text(json.dumps(out,indent=2)+'\n')
print(json.dumps({k:v for k,v in out.items() if k not in ('clock_samples','dht_wire')},indent=2))
