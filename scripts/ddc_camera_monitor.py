#!/usr/bin/env python3
"""Record PS5 camera frames and timestamp candidate image losses (no audio).

Detector is calibrated for the current red PS5 menu and fixed camera framing.
Candidates require visual review; they are not HDMI electrical measurements.
"""
import argparse,json,pathlib,subprocess,threading,queue,time,re,signal
import numpy as np
from PIL import Image

def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',type=pathlib.Path,required=True);p.add_argument('--seconds',type=int,default=75);p.add_argument('--fps',type=int,choices=[10,30],default=30);a=p.parse_args();a.output.mkdir(parents=True,exist_ok=False)
 log=(a.output/'ffmpeg.log').open('w');metadata=queue.Queue();clock={'start':None};rows=[];events=[];baseline=[];active=False;dark_frames=0;normal_frames=0;last_frame=None;last_time=None
 cmd=['ffmpeg','-hide_banner','-nostdin','-nostats','-use_wallclock_as_timestamps','1','-f','avfoundation','-framerate','30','-video_size','1280x720','-pixel_format','nv12','-i','Insta360 Link 2C:none','-t',str(a.seconds),'-vf',f'fps={a.fps},scale=640:360,format=rgb24,showinfo','-pix_fmt','rgb24','-f','rawvideo','pipe:1']
 started=time.time();cap=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,bufsize=0)
 enc_log=(a.output/'encoder.log').open('w');enc=subprocess.Popen(['ffmpeg','-hide_banner','-loglevel','error','-nostdin','-f','rawvideo','-pix_fmt','rgb24','-video_size','640x360','-framerate',str(a.fps),'-i','pipe:0','-an','-c:v','libx264','-preset','ultrafast','-crf','18','-y',str(a.output/'video.mp4')],stdin=subprocess.PIPE,stderr=enc_log)
 def stderr():
  for raw in iter(cap.stderr.readline,b''):
   line=raw.decode(errors='replace');log.write(line);log.flush()
   m=re.search(r'start: ([-\d.]+)',line)
   if m:clock['start']=float(m.group(1))
   m=re.search(r'\bn:\s*(\d+)\s+pts:\s*[-\d]+\s+pts_time:([-\d.e+]+)',line)
   if m:metadata.put((int(m.group(1)),float(m.group(2))))
 t=threading.Thread(target=stderr,daemon=True);t.start()
 def save(frame,label):Image.fromarray(frame).save(a.output/f'{label}.jpg',quality=92)
 try:
  n=0
  while True:
   raw=bytearray();needed=640*360*3
   while len(raw)<needed:
    b=cap.stdout.read(needed-len(raw))
    if not b:break
    raw.extend(b)
   if len(raw)!=needed:break
   received=time.time();number,pts=metadata.get(timeout=5);assert number==n
   frame=np.frombuffer(raw,dtype=np.uint8).reshape(360,640,3);enc.stdin.write(raw)
   roi=frame[45:300,80:560].astype(np.float32);r,g,b=roi[:,:,0],roi[:,:,1],roi[:,:,2]
   red=float(((r>g*1.25)&(r>b*1.15)&(r>70)).mean());chroma=float((r-(g+b)/2).mean());luma=float((.2126*r+.7152*g+.0722*b).mean())
   source=pts if pts>1e8 else (clock['start']+pts if clock['start'] is not None else None)
   row={'frame':n,'ptsSeconds':pts,'sourceWallUnix':source,'receivedWallUnix':received,'redFraction':red,'redChroma':chroma,'luma':luma};rows.append(row)
   if n==0:save(frame,'first-frame');print('CAMERA RECORDING',json.dumps({'sourceWallUnix':source,'receivedWallUnix':received}),flush=True)
   if a.fps<=n<6*a.fps:baseline.append((red,chroma,luma))
   if n==6*a.fps:
    reference=np.median(np.array(baseline),axis=0)
    if reference[0]<.1 or reference[1]<10:raise RuntimeError('Red PS5 menu not visible enough for this detector')
    print('BASELINE READY',reference.tolist(),flush=True);(a.output/'baseline.json').write_text(json.dumps({'redFraction':float(reference[0]),'redChroma':float(reference[1]),'luma':float(reference[2]),'roi':[80,45,560,300],'fps':a.fps,'detectorVersion':2})+'\n')
   if n>=6*a.fps:
    # Warm reflections can retain red chroma on an entirely blank panel.
    # Use loss of the calibrated red-menu pixel fraction; review candidates.
    dark=red<max(.015,float(reference[0])*.2)
    dark_frames=dark_frames+1 if dark else 0;normal_frames=normal_frames+1 if not dark else 0
    if dark_frames==1:
     candidate_start=row.copy();save(frame,f'candidate-start-{n:05}');
     if last_frame is not None:save(last_frame,f'before-{n:05}')
    if normal_frames==1:recovery_start=row.copy()
    if dark_frames==3 and not active:
     active=True;events.append({'type':'image_loss_candidate','start':candidate_start});print('IMAGE LOSS CANDIDATE',candidate_start['sourceWallUnix'],flush=True)
    if active and normal_frames==3:
     active=False;events[-1]['recovered']=recovery_start;events[-1]['recoveryConfirmedAt']=row.copy();save(frame,f'recovered-{n:05}');print('IMAGE RECOVERED',source,flush=True)
   last_frame=frame.copy();last_time=received;n+=1
 except KeyboardInterrupt:cap.send_signal(signal.SIGINT)
 finally:
  if cap.poll() is None:cap.send_signal(signal.SIGINT)
  try:cap.wait(timeout=5)
  except subprocess.TimeoutExpired:cap.kill();cap.wait()
  enc.stdin.close();enc.wait(timeout=10);t.join(timeout=2);log.close();enc_log.close()
  (a.output/'frames.json').write_text(json.dumps(rows)+'\n');(a.output/'events.json').write_text(json.dumps(events,indent=2)+'\n')
  (a.output/'clock.json').write_text(json.dumps({'processStartedWallUnix':started,'inputStartUnix':clock['start'],'lastReceivedWallUnix':last_time,'timestampMeaning':'FFmpeg input wallclock at capture delivery; not sensor exposure time. Camera/USB latency remains.'},indent=2)+'\n')
  print('CAMERA STOPPED',len(rows),'frames;',len(events),'loss candidates',flush=True)
 if not rows:raise RuntimeError('No camera frames')
if __name__=='__main__':main()
