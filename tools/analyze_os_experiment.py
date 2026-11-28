#!/usr/bin/env python3
"""Validate actual standalone FreeRTOS experiments; no expected measurements."""
import argparse,json,re,bisect,hashlib
from pathlib import Path
from analyze_lab3 import stats,vcd,pulses
from uart_timing_lab3 import decode
p=argparse.ArgumentParser();p.add_argument('directory',type=Path);a=p.parse_args();root=a.directory
cfg=json.loads((root/'inputs.json').read_text());run=json.loads((root/'diagnostic.result.json').read_text());name=cfg['scenario'];lines=run['lines']
def numbers(line):return {k:int(v) for k,v in re.findall(r'\b(\w+)=(-?\d+)',line)}
out={'scenario':name,'ELF_sha256':hashlib.sha256((root/'firmware.elf').read_bytes()).hexdigest(),'capture_valid':run['valid_capture'],'checks':{},'measured':{}}
checks=out['checks'];m=out['measured'];checks['identity']=run['identity_ok'] and out['ELF_sha256']==cfg['sha256']['firmware.elf']
if name=='os-bench':
 checks['done']=run['done'] and not run['fatal'];inversion={kind:[numbers(l)['wait_us'] for l in lines if l.startswith('INVERSION kind='+kind+' ')] for kind in ['mutex','binary']};m['inversion_wait_us']={k:stats(v) for k,v in inversion.items()};checks['inversion_30_each']=all(len(x)==30 for x in inversion.values())
 for head in ['STARVE','QUEUE']:
  rows=[numbers(l) for l in lines if l.startswith(head+' ')];m[head.lower()]=rows[0] if rows else {}
 checks['starvation_and_recovery']=m['starve'].get('low_steps')==0 and m['starve'].get('idle_us')==0 and m['starve'].get('low_us')==0 and m['starve'].get('recovery_steps',0)>0
 checks['queue_overflow_timeout']=all(m['queue'].get(k)==v for k,v in {'produced':100,'kept':4,'lost':96,'timeout':1}.items())
 for head in ['CONTEXT','ISR_WAKE']:
  values=[numbers(l)['us'] for l in lines if l.startswith(head+' ')];m[head.lower()+'_internal_us']=stats(values);checks[head.lower()+'_32']=len(values)==32
 end,signals=vcd(root/'raw.vcd',cfg['capture']);marker=pulses(signals['notify_marker']);checks['native_markers_64']=len(marker)==64;m['notify_marker_us']=stats([(b-a)/1000 for a,b in marker[:32]])
 tick_starts=[t for t,level in signals['tick'] if level];wake=[]
 for rise,fall in marker[32:64]:
  i=bisect.bisect_right(tick_starts,rise)-1
  if i>=0:wake.append((fall-tick_starts[i])/1000)
 m['isr_entry_to_task_native_us']=stats(wake);m['tick_native_us']=stats([(b-a)/1000 for a,b in pulses(signals['tick'])]);m['method']='PA7 immediately before referenceclock/notify, low after ulTaskNotifyTake; ISR uses priorPC6tickentry. Marker includes instrumentation. UART/internalvalues retained separately.'
elif name=='os-stack-ref':
 rows=[numbers(l) for l in lines if l.startswith('STACK ')];m['stack']=rows[0] if rows else {};checks['reference']=run['done'] and not run['fatal'] and m['stack'].get('mode')==2 and m['stack'].get('free_words',0)>0 and m['stack'].get('guard_changed')==0
elif name=='os-stack-on':checks['overflow_hook']=run['fatal']=='FATAL stack_overflow worker'
elif name=='os-stack-off':
 rows=[numbers(l) for l in lines if l.startswith('STACK ')];m['stack']=rows[0] if rows else {};checks['unchecked_corruption']=run['done'] and not run['fatal'] and m['stack'].get('mode')==4 and m['stack'].get('guard_changed',0)>0 and m['stack'].get('free_words')==0
elif name=='os-heap':
 m['heap']=[numbers(l) for l in lines if l.startswith('HEAP ')];checks['malloc_hook']=run['fatal']=='FATAL malloc_failed heap=128' and bool(m['heap']) and m['heap'][0].get('request')==1024
out['experiment_verified']=out['capture_valid'] and all(checks.values());out['result_scope']='Executeddiagnostic;expectedfaultisexperimentresult,notproductFRfailure';(root/'experiment.result.json').write_text(json.dumps(out,indent=2)+'\n');print(json.dumps(out,indent=2))
