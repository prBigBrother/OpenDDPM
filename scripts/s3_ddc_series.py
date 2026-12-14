#!/usr/bin/env python3
"""Passive S3 recordings in one USB session; no C3/API or bus-driving operations."""
import argparse,json,pathlib,time
from s3_ddc_analyzer import open_analyzer,read_event,unpack_capture

def main():
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('--output',type=pathlib.Path,required=True)
 p.add_argument('--windows',type=int,default=3)
 p.add_argument('--samples',type=int,default=4000000)
 p.add_argument('--rate',type=int,choices=[1000000,2000000,5000000],default=2000000)
 a=p.parse_args()
 if not 1<=a.windows<=100 or not 1024<=a.samples<=4000000 or a.samples%32:p.error('Invalid windows/samples')
 a.output.mkdir(parents=True,exist_ok=False)
 port,info=open_analyzer();summary=[]
 try:
  for n in range(a.windows):
   port.write(f'capture_rle {a.samples} {a.rate} 0\n'.encode());deadline=time.monotonic()+15;armed=None
   while True:
    event=read_event(port,deadline)
    if event.get('event')=='armed':armed=time.time();print('RECORDING',n+1,flush=True)
    if event.get('event')=='data':break
   assert armed and event['samples']==a.samples and event['channels']==8
   size=event.get('bytes',a.samples);assert isinstance(size,int) and 0<size<=5*a.samples
   payload=bytearray();deadline=time.monotonic()+35
   while len(payload)<size and time.monotonic()<deadline:payload.extend(port.read(min(65536,size-len(payload))))
   if len(payload)!=size:raise RuntimeError('Incomplete transfer')
   data=unpack_capture(payload,event);assert read_event(port,time.monotonic()+5)['event']=='done'
   end=time.time();out=a.output/f'capture-{n+1:03}'
   out.with_suffix('.bin').write_bytes(data)
   meta={**event,'fileEncoding':'raw','device':info,'pins':[8,9,10],'armedAtUnix':armed,'downloadCompleteAtUnix':end}
   out.with_suffix('.json').write_text(json.dumps(meta,indent=2)+'\n');summary.append(meta)
   print('SAVED',n+1,'samples',len(data),'wireBytes',len(payload),'elapsed',round(end-armed,3),flush=True)
  port.write(b'info\n');after=read_event(port,time.monotonic()+5);(a.output/'after-info.json').write_text(json.dumps(after,indent=2)+'\n')
 finally:
  port.close();(a.output/'series.json').write_text(json.dumps(summary,indent=2)+'\n')
if __name__=='__main__':main()
