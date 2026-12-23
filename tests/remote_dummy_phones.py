#!/usr/bin/env python3
"""Authorized hardware exercise: three paired Noise clients, no pump commands.

Uses the panel's physical USB administration through a private Mac-side FIFO.
Pairing material stays in private files / captured subprocess pipes, never logs.
"""
import argparse
import ctypes as c
import json
import logging
import os
from pathlib import Path
import subprocess
import time
from websockets.sync.client import connect

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--mac',default='mac-mini')
parser.add_argument('--seconds',type=int,default=90)
parser.add_argument('--reconnect',action='store_true')
args=parser.parse_args()
root=Path(__file__).resolve().parents[1]
lib=c.CDLL(str(root/'build/desktop/relay/libheisha_noise_api.so'))
lib.hn_new.restype=c.c_void_p
lib.hn_new.argtypes=[c.c_int,c.c_int,c.c_void_p,c.c_void_p,c.c_void_p,c.c_void_p]
for name,types in {'hn_keypair':[c.c_void_p,c.c_void_p],'hn_write':[c.c_void_p,c.c_void_p,c.c_size_t],
                   'hn_read':[c.c_void_p,c.c_void_p,c.c_size_t],'hn_free':[c.c_void_p],
                   'hn_seal':[c.c_void_p,c.c_void_p,c.c_size_t,c.c_size_t],'hn_open':[c.c_void_p,c.c_void_p,c.c_size_t]}.items():
 getattr(lib,name).argtypes=types
ssh=['ssh','-x','-o','BatchMode=yes','-o','ClearAllForwardings=yes',args.mac]
def command(value):
 assert all(ch.isalnum() or ch in ' .:/-' for ch in value)
 subprocess.run(ssh+[f'printf "%s\\n" "{value}" > /tmp/heisha-remote-commands'],check=True,capture_output=True,timeout=8)
def read_qr(number):
 for _ in range(25):
  result=subprocess.run(ssh+[f'cat ~/Projects/etc/heisha-panel/dummy-pair-{number}.json'],text=True,capture_output=True,timeout=8)
  if result.returncode==0:
   data=json.loads(result.stdout)
   assert data['expires']>time.time(), 'Panel clock has not synchronized'
   return data
  time.sleep(.1)
 raise TimeoutError('No pairing invitation from USB console')
def key(value):return (c.c_ubyte*32).from_buffer_copy(bytes.fromhex(value))
class Phone:
 def __init__(self,configuration,pairing):
  self.config=configuration;self.sid=os.urandom(16);self.count=0;self.last=0;self.max_gap=0
  self.private=key(configuration['private']);self.panel=key(configuration['key'])
  secret=key(configuration['secret']) if pairing else None
  self.noise=lib.hn_new(1,int(pairing),self.private,self.panel,secret,c.c_char_p(self.sid))
  if not self.noise:raise RuntimeError('Noise initialization failed')
  self.ws=connect(configuration['server']+'/'+configuration['channel'],open_timeout=8,ping_interval=20,max_size=2112,proxy=None)
  first=self.write()
  self.send(1 if pairing else 4,(bytes.fromhex(configuration['ticket']) if pairing else b'')+first)
  _,message=self.receive(2 if pairing else 5,10)
  assert lib.hn_read(self.noise,c.c_char_p(message),len(message))==0
  if pairing:self.send(3,self.write())
 def write(self):
  buf=c.create_string_buffer(512);n=lib.hn_write(self.noise,buf,512)
  if n<0:raise RuntimeError('Handshake failed')
  return buf.raw[:n]
 def send(self,kind,data):self.ws.send(b'HP\x02'+bytes([kind])+self.sid+data)
 def receive(self,kind,timeout):
  deadline=time.monotonic()+timeout
  while time.monotonic()<deadline:
   data=self.ws.recv(timeout=max(.01,deadline-time.monotonic()))
   if isinstance(data,bytes) and len(data)>=20 and data[:3]==b'HP\x02' and data[4:20]==self.sid and data[3]==kind:return kind,data[20:]
  raise TimeoutError('No matching frame')
 def decrypt(self,data):
  buf=c.create_string_buffer(data,2064);n=lib.hn_open(self.noise,buf,len(data))
  if n<0:raise RuntimeError('Encrypted frame was not accepted')
  return buf.raw[:n]
 def ping(self):
  buf=c.create_string_buffer(b'ping',2064);n=lib.hn_seal(self.noise,buf,4,2064)
  if n<0:raise RuntimeError('Cannot encrypt keepalive')
  self.send(6,buf.raw[:n])
 def ready(self):
  _,data=self.receive(6,10);assert self.decrypt(data)==b'ready';self.ping()
 def snapshot(self):
  _,data=self.receive(6,5);view=json.loads(self.decrypt(data))
  assert view['type']=='heisha-panel.cv' and view['version']==1
  assert 'tank_temperature' in view and 'next_schedule_action' in view
  now=time.monotonic()
  if self.last:self.max_gap=max(self.max_gap,now-self.last)
  self.last=now;self.count+=1
 def close(self):
  self.ws.close();lib.hn_free(self.noise);self.noise=None

phones=[]
try:
 if args.reconnect:
  saved=json.loads((Path.home()/'Projects/etc/heisha-panel/dummy-phones.json').read_text())
  for config in saved:
   phone=Phone(config,False);phones.append(phone);phone.ready()
 else:
  for i in range(1,4):
   subprocess.run(ssh+[f'rm -f ~/Projects/etc/heisha-panel/dummy-pair-{i}.json'],check=True,capture_output=True)
   command('remote pair');time.sleep(.4);config=read_qr(i)
   private=(c.c_ubyte*32)();public=(c.c_ubyte*32)();assert lib.hn_keypair(private,public)==0
   config['private']=bytes(private).hex()
   phone=Phone(config,True);phones.append(phone)
   time.sleep(.5);command('remote approve '+str(i));phone.ready()
   print('Dummy phone',i,'paired and authenticated',flush=True)
  saved=[{k:p.config[k] for k in ['server','channel','key','private']} for p in phones]
  folder=Path.home()/'Projects/etc/heisha-panel';folder.mkdir(parents=True,exist_ok=True)
  fd=os.open(folder/'dummy-phones.json',os.O_WRONLY|os.O_CREAT|os.O_TRUNC,0o600)
  with os.fdopen(fd,'w') as f:json.dump(saved,f)
 deadline=time.monotonic()+args.seconds;next_ping=time.monotonic()+8
 while time.monotonic()<deadline:
  for phone in phones:phone.snapshot()
  if time.monotonic()>=next_ping:
   for phone in phones:phone.ping()
   next_ping=time.monotonic()+8
 command('remote status')
 print('Three simultaneous encrypted clients passed:',json.dumps([{'phone':i+1,'snapshots':p.count,'max_gap_seconds':round(p.max_gap,2)} for i,p in enumerate(phones)]),flush=True)
finally:
 for phone in phones:
  if phone.noise:phone.close()
