#!/usr/bin/env python3
"""Functional tests of the shared production session manager, with three phones.

Uses the published Noise-C APIs; no network, hardware or pump commands.
"""
import ctypes as c
import json
import os
import sys
from pathlib import Path
import subprocess
import tempfile
import time

root=Path(__file__).resolve().parents[1]
build=root/'build/desktop'
suffix='.dylib' if sys.platform=='darwin' else '.so'
library=Path(os.environ.get('NOISE_LIBRARY',build/'relay'/('libheisha_noise_api'+suffix)))
lib=c.CDLL(str(library))
lib.hn_new.restype=c.c_void_p
lib.hn_new.argtypes=[c.c_int,c.c_int,c.c_void_p,c.c_void_p,c.c_void_p,c.c_void_p]
for name,types in {'hn_keypair':[c.c_void_p,c.c_void_p],'hn_write':[c.c_void_p,c.c_void_p,c.c_size_t],
                   'hn_read':[c.c_void_p,c.c_void_p,c.c_size_t],'hn_free':[c.c_void_p],
                   'hn_seal':[c.c_void_p,c.c_void_p,c.c_size_t,c.c_size_t],'hn_open':[c.c_void_p,c.c_void_p,c.c_size_t]}.items():getattr(lib,name).argtypes=types

with tempfile.TemporaryDirectory(prefix='heisha-secure-') as folder:
 path=Path(folder)
 stub=path/'platform.c'
 stub.write_text('''
#include "panel_remote.h"
#include <string.h>
#include <stdio.h>
#include "panel_relay_control.h"
static char saved[1536];
int fail_save, fail_load, saves, requested_name;
const char *phone_name(int slot) {
 static panel_remote_view_t view;
 panel_remote_view(&view);
 return view.names[slot];
}
bool legacy(void){
 size_t n=strlen(saved);
 if(!n || saved[n-1]!='}' || strstr(saved,"write")) return false;
 // First phone was read-only, second predates flags, third had control.
 const char suffix[]=",\\\"write1\\\":false,\\\"write3\\\":true}";
 if(n+sizeof(suffix)>sizeof(saved))return false;
 strcpy(saved+n-1,suffix);
 return true;
}
bool panel_settings_relay_load(char *out,size_t cap){if(fail_load==2){strcpy(out,"{}");return true;}if(fail_load||strlen(saved)>=cap)return false;strcpy(out,saved);return true;}
bool panel_settings_relay_save(const char *text){if(fail_save||strlen(text)>=sizeof(saved))return false;++saves;strcpy(saved,text);return true;}
int starts;
bool panel_remote_platform_start(void){++starts; return true;}
int edits;
unsigned panel_relay_execute(uint64_t now, const panel_offer_t *offer, unsigned action, int *value) {
  (void)now; (void)offer;
  if (action >= REMOTE_CONTROL_COUNT) return RELAY_UNSUPPORTED;
  if (action == REMOTE_TANK_GOAL && *value == 1) { *value = 51; return RELAY_OK; }
  if (action != REMOTE_ROOM_TARGET || *value != 5) return RELAY_LIMIT;
  *value = 210;
  return RELAY_OK;
}
bool panel_relay_apply(uint64_t now,const panel_offer_t *offer,unsigned action,int value){
 (void)now;(void)offer;
 if(action!=REMOTE_ROOM_TARGET || value!=210)return false;
 ++edits;return true;
}
bool panel_relay_snapshot(uint64_t now,char *out,size_t cap,panel_offer_t *offer,int32_t result){
 (void)now;
 requested_name = offer->request_phone_name;
 return snprintf(out,cap,"{\\\"type\\\":\\\"snapshot\\\",\\\"seq\\\":%u,\\\"result\\\":%d}",offer->sequence,result)>0;
}
''')
 output=path/'remote.so'
 subprocess.run(['cc','-shared','-fPIC','-std=c11','-pthread','-Wall','-Wextra','-Werror','-I',str(root/'main'),'-I',str(root/'main/relay'),'-I',str(build/'_deps/panel_cjson-src'),
   str(root/'main/relay/panel_remote.c'),str(stub),str(build/'_deps/panel_cjson-src/cJSON.c'),str(library),'-Wl,-rpath,'+str(library.parent),'-o',str(output)],check=True)
 remote=c.CDLL(str(output))
 remote.panel_remote_enable.argtypes=[c.c_char_p];remote.panel_remote_enable.restype=c.c_bool
 remote.panel_remote_pair.argtypes=[c.c_void_p,c.c_size_t];remote.panel_remote_pair.restype=c.c_bool
 remote.panel_remote_next.argtypes=[c.c_void_p,c.c_size_t];remote.panel_remote_next.restype=c.c_size_t
 remote.panel_remote_receive.argtypes=[c.c_void_p,c.c_size_t]
 remote.panel_remote_remove.restype=c.c_bool
 remote.phone_name.restype=c.c_char_p
 saves=c.c_int.in_dll(remote,'saves')
 def announce(label):
  body=b'name:'+label
  buf=c.create_string_buffer(body,128)
  n=lib.hn_seal(session,buf,len(body),128);assert n>0
  tx(packet(6,sid,buf.raw[:n]))
 def key(text):return (c.c_ubyte*32).from_buffer_copy(bytes.fromhex(text))
 def packet(kind,sid,data):return b'HP\x02'+bytes([kind])+sid+data
 def tx(data):remote.panel_remote_receive(c.c_char_p(data),len(data))
 def next_packet():
  out=c.create_string_buffer(2112);n=remote.panel_remote_next(out,2112);return out.raw[:n]
 def write(session):
  out=c.create_string_buffer(512);n=lib.hn_write(session,out,512);assert n>0;return out.raw[:n]
 def decrypt(session,data):
  out=c.create_string_buffer(data,2064);n=lib.hn_open(session,out,len(data));assert n>=0;return out.raw[:n]
 sessions={}
 def receive_for(sid,timeout=4):
  until=time.monotonic()+timeout
  while time.monotonic()<until:
   data=next_packet()
   if data and data[4:20]==sid:return data
   if data and data[3]==6 and data[4:20] in sessions:decrypt(sessions[data[4:20]],data[20:])
   time.sleep(.01)
  raise TimeoutError('No frame for this phone')
 remote.panel_remote_endpoint.restype=c.c_bool
 remote.panel_remote_disable.restype=c.c_bool
 remote.panel_remote_init()
 assert remote.panel_remote_disable() and not remote.panel_remote_remove(0)
 out=c.create_string_buffer(768);assert not remote.panel_remote_pair(out,768)
 assert next_packet()==b''
 assert remote.panel_remote_enable(b'wss://relay.test')
 assert not remote.panel_remote_endpoint(out,768)
 assert c.c_int.in_dll(remote,'starts').value==0
 # Closing the QR screen cancels its invitation without disabling the relay.
 assert remote.panel_remote_pair(out,768) and remote.panel_remote_endpoint(out,768)
 remote.panel_remote_cancel_pair()
 assert not remote.panel_remote_endpoint(out,768)
 phones=[]
 for index in [-1,0,1,2]:
  assert remote.panel_remote_pair(out,768);qr=json.loads(out.value)
  private=(c.c_ubyte*32)();public=(c.c_ubyte*32)();assert lib.hn_keypair(private,public)==0
  sid=bytes([255 if index < 0 else index+1])*16
  session=lib.hn_new(1,1,private,key(qr['key']),key(qr['secret']),c.c_char_p(sid));assert session
  sessions[sid]=session
  tx(packet(1,sid,bytes.fromhex(qr['ticket'])+write(session)))
  response=receive_for(sid);assert response[3]==2 and response[4:20]==sid
  assert lib.hn_read(session,c.c_char_p(response[20:]),len(response)-20)==0
  # The first pairing message alone must not grant access.
  for _ in range(3):
   response=next_packet()
   assert not response or response[4:20]!=sid
  if index == -1:
   # Failed persistence cannot grant a session or occupy a phone slot.
   failure=c.c_int.in_dll(remote,'fail_save')
   failure.value=1
   tx(packet(3,sid,write(session)))
   failure.value=0
   assert not next_packet() and not remote.panel_remote_endpoint(out,768)
   lib.hn_free(sessions.pop(sid))
   continue
  tx(packet(3,sid,write(session)))
  response=receive_for(sid);assert response[4:20]==sid and decrypt(session,response[20:])==b'ready'
  response=receive_for(sid);assert response[4:20]==sid and json.loads(decrypt(session,response[20:]))['type']=='snapshot'
  assert not c.c_int.in_dll(remote,'requested_name').value
  announce(b'Ignored while pairing')
  assert remote.phone_name(index)==b''
  def edit(seq,action=0):
   body=b'C1'+seq.to_bytes(4,'big')+bytes([action,0,210])
   buf=c.create_string_buffer(body,64)
   n=lib.hn_seal(session,buf,len(body),64);assert n>0
   tx(packet(6,sid,buf.raw[:n]))
   return json.loads(decrypt(session,receive_for(sid)[20:]))['result']
  assert edit(1)==1 and edit(1)==-1
  assert c.c_int.in_dll(remote,'edits').value==index+1
  def tap(i,step,seq=3,action=0,fmt=b'C2'):
   body=fmt+i.to_bytes(4,'big')+seq.to_bytes(4,'big')+bytes([action,0,step])
   buf=c.create_string_buffer(body,64)
   n=lib.hn_seal(session,buf,len(body),64);assert n>0
   tx(packet(6,sid,buf.raw[:n]))
  tap(1,5);tap(2,7);tap(3,5)
  for i,code,value in [(1,0,210),(2,6,7),(3,0,210)]:
   assert decrypt(session,receive_for(sid)[20:])==b'R2'+i.to_bytes(4,'big')+bytes([code,0,value])
  phones.append((private,qr['key'],session))
 assert not remote.panel_remote_pair(out,768)
 # Reconnect all three without waiting for the old sessions to expire.
 for index,(private,panel_key,session) in enumerate(phones):
  sid=bytes([index+4])*16
  session=lib.hn_new(1,0,private,key(panel_key),None,c.c_char_p(sid));assert session
  sessions[sid]=session
  tx(packet(4,sid,write(session)))
  response=receive_for(sid);assert response[3]==5 and response[4:20]==sid
  assert lib.hn_read(session,c.c_char_p(response[20:]),len(response)-20)==0
  response=next_packet();assert decrypt(session,response[20:])==b'ready'
  announce(b'bad\nname')
  announce(b'bad\xff')
  announce(b'x'*49)
  assert remote.phone_name(index)==b''
  announce(('Device '+str(index)).encode())
  assert remote.phone_name(index)==('Device '+str(index)).encode()
 assert remote.panel_remote_disable()
 assert not remote.panel_remote_endpoint(out,768) and not next_packet()
 assert remote.panel_remote_enable(b'wss://relay.test')
 assert remote.panel_remote_endpoint(out,768)
 # Reload the same three identities with false, absent and true legacy flags.
 remote.legacy.restype=c.c_bool
 fail_load=c.c_int.in_dll(remote,'fail_load')
 fail_load.value=1
 remote.panel_remote_init()
 assert not remote.panel_remote_enable(b'wss://other.test')
 assert not remote.panel_remote_remove(0)
 fail_load.value=2
 remote.panel_remote_init()
 assert not remote.panel_remote_enable(b'wss://other.test')
 fail_load.value=0
 assert remote.legacy()
 remote.panel_remote_init()
 for index,(private,panel_key,_) in enumerate(phones):
  sid=bytes([9+index])*16
  session=lib.hn_new(1,0,private,key(panel_key),None,c.c_char_p(sid));assert session
  sessions[sid]=session
  tx(packet(4,sid,write(session)))
  response=receive_for(sid);assert response[3]==5
  assert lib.hn_read(session,c.c_char_p(response[20:]),len(response)-20)==0
  assert decrypt(session,receive_for(sid)[20:])==b'ready'
  assert json.loads(decrypt(session,receive_for(sid)[20:]))['seq']==1
  assert c.c_int.in_dll(remote,'requested_name').value
  old=('Device '+str(index)).encode()
  assert remote.phone_name(index)==old
  before=saves.value
  label=[old,'Renée'.encode(),b'New name'][index]
  failure.value=int(index==2)
  announce(label)
  failure.value=0
  assert saves.value==before+(index==1)
  assert remote.phone_name(index)==(label if index==1 else old)
  # A settings edit and a reset use the same session, including after a failed save.
  updated=('Renamed '+str(index)).encode()
  before=saves.value
  announce(updated)
  assert remote.phone_name(index)==updated
  announce(updated)
  assert saves.value==before+1
  announce(old)
  assert remote.phone_name(index)==old and saves.value==before+2
  tap(1,1,seq=0,action=255)
  tap(2,1,seq=1,action=1,fmt=b'C3')
  tap(3,1,seq=1,action=1)
  for i,code,value in [(1,11,0),(2,11,0),(3,0,51)]:
   assert decrypt(session,receive_for(sid)[20:])==b'R2'+i.to_bytes(4,'big')+bytes([code,0,value])
  assert edit(1,action=255)==-1
  assert edit(2)==2 and c.c_int.in_dll(remote,'edits').value==4+index
 for session in sessions.values():lib.hn_free(session)
 for index in range(3):
  assert remote.panel_remote_remove(index)
  assert remote.phone_name(index)==b''
 assert not remote.panel_remote_endpoint(out,768)
 assert remote.panel_remote_pair(out,768) and remote.panel_remote_endpoint(out,768)
 assert remote.panel_remote_disable() and not remote.panel_remote_endpoint(out,768)
 assert next_packet()==b''
print('Three pairings, legacy profiles, C1 and C2 control, telemetry, reconnect and revocation passed.')
