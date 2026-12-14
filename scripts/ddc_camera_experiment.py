#!/usr/bin/env python3
"""Synchronize camera/S3 readiness before a bounded read-only DDC experiment."""
import os,sys,pathlib,json,urllib.request,uuid,subprocess,threading,time,argparse,signal,math

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',type=pathlib.Path,required=True);p.add_argument('--mode',choices=['request','invalid_request','guarded_read','reply','read','none','quiet'],default='request');p.add_argument('--phase-seconds',type=int,default=20);p.add_argument('--interval',type=float,default=.4);p.add_argument('--analyzer-rate',type=int,choices=[1000000,2000000],default=2000000);a=p.parse_args()
 if not 5<=a.phase_seconds<=180 or not .1<=a.interval<=10:p.error('phase-seconds must be 5..180; interval .1..10')
 monitor_serial=os.environ.get('OPENDDPM_MONITOR_SERIAL','').strip()
 if not monitor_serial:p.error('Set OPENDDPM_MONITOR_SERIAL to the target display serial')
 a.output.mkdir(parents=True,exist_ok=False)
 root=pathlib.Path(__file__).resolve().parents[1];private=json.loads((root/'local/c3-usb-test-2026-11-16/controller-private.json').read_text())
 def req(path,body=None,method=None):return json.load(urllib.request.urlopen(urllib.request.Request('http://'+private['LAST_IP']+path,data=json.dumps(body).encode() if body is not None else None,method=method,headers={'Authorization':'Bearer '+private['API_TOKEN'],'Content-Type':'application/json'}),timeout=6))
 def pause(v):return req('/api/v1/diagnostics/ddc',{'version':1,'paused':v},'PUT')
 cam_ready=threading.Event();s3_ready=threading.Event();children=[];logs=[];rows=[];record={'mode':a.mode,'intervalSeconds':a.interval,'phaseSeconds':a.phase_seconds,'analyzerRate':a.analyzer_rate,'processStartedUnix':time.time()}
 def spawn(name,command,ready,needle):
  log=(a.output/(name+'-process.log')).open('w');logs.append(log);proc=subprocess.Popen(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,bufsize=1);children.append(proc)
  def pump():
   for line in proc.stdout:
    log.write(line);log.flush()
    if needle in line:ready.set()
    if any(x in line for x in ['BASELINE READY','CANDIDATE','RECOVERED','STOPPED','RECORDING 1\n','Traceback']):print(name,line.strip(),flush=True)
  threading.Thread(target=pump,daemon=True).start();return proc
 def wait_ready(event,proc,seconds):
  end=time.monotonic()+seconds
  while not event.wait(.2):
   if proc.poll() is not None or time.monotonic()>end:raise RuntimeError('Recorder not ready')
 def healthy():
  if any(x.poll() is not None for x in children):raise RuntimeError('Recorder stopped before test completion')
 try:
  before=pause(True);assert before['backgroundQuiet'];record['before']=before
  if before.get('lastResult')=='fault_latched':raise RuntimeError('DDC fault is latched; rearm before a new comparison')
  cam=spawn('camera',[sys.executable,str(root/'scripts/ddc_camera_monitor.py'),'--output',str(a.output/'camera'),'--seconds',str(a.phase_seconds+100)],cam_ready,'BASELINE READY');wait_ready(cam_ready,cam,25)
  s3=spawn('s3',[sys.executable,str(root/'scripts/s3_ddc_series.py'),'--output',str(a.output/'ddc'),'--windows',str(math.ceil((a.phase_seconds+25)/(4000000/a.analyzer_rate+1.3))),'--rate',str(a.analyzer_rate)],s3_ready,'RECORDING 1\n');wait_ready(s3_ready,s3,35)
  healthy();record['bothReadyUnix']=time.time();print('BOTH RECORDERS READY; baseline 5 seconds',flush=True);time.sleep(5);healthy()
  record['phaseStartUnix']=time.time();print('DDC PHASE START',a.mode,record['phaseStartUnix'],flush=True)
  if a.mode!='none':pause(False)
  end=time.monotonic()+a.phase_seconds
  while time.monotonic()<end:
   healthy()
   if (a.output/'STOP').exists():break
   t=time.time()
   if a.mode not in ['none','quiet']:
    try:r=req('/api/v1/ddc',{'version':1,'requestID':str(uuid.uuid4()),'operation':'diagnostic_vcp_'+a.mode,'serial':monitor_serial,'register':96})
    except Exception as e:r={'error':type(e).__name__}
    rows.append({'atUnix':t,'finishedUnix':time.time(),'reply':r})
    with (a.output/'requests.jsonl').open('a') as progress:progress.write(json.dumps(rows[-1])+'\n')
    if len(rows)%5==0:print('DDC PROGRESS',len(rows),'requests;',sum(bool(x['reply'].get('ok')) for x in rows),'OK',flush=True)
    serious=['arbitration_lost','nack','timeout','fifo_error','fault_latched']
    snapshot=req('/api/v1/diagnostics/ddc')
    increased=[k for k in serious if snapshot['results'][k]>before['results'][k]]
    if increased or r.get('error') in serious:
     record['stoppedOnError']=increased or [r['error']];record['transportFailureSnapshot']=snapshot;break
   time.sleep(max(0,a.interval-(time.time()-t)))
  record['after']=pause(True);record['phaseEndUnix']=time.time();print('DDC PHASE STOP; post-observation 15 seconds',len(rows),'requests',flush=True);time.sleep(15)
  # An early stop leaves more passive windows; allow them to finish.
  s3.wait(timeout=a.phase_seconds+35);assert s3.returncode==0
  cam.send_signal(signal.SIGINT);cam.wait(timeout=15);assert cam.returncode==0
 finally:
  try:record['final']=pause(True)
  except Exception as e:record['finalPauseError']=type(e).__name__
  record['requests']=rows;record['finishedUnix']=time.time();(a.output/'experiment.json').write_text(json.dumps(record,indent=2)+'\n')
  for child in children:
   if child.poll() is None:
    child.send_signal(signal.SIGINT)
    try:child.wait(timeout=10)
    except subprocess.TimeoutExpired:child.kill();child.wait()
  for log in logs:log.close()
  print('EXPERIMENT FINISHED; DDC PAUSED' if record.get('final',{}).get('paused') else 'EXPERIMENT FINISHED; FINAL PAUSE UNCONFIRMED',flush=True)
if __name__=='__main__':main()
