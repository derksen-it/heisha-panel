#!/usr/bin/env python3
"""Functional tests of the shared production session manager, with three phones.

Uses the published Noise-C APIs; no network, hardware or pump commands.
"""
import ctypes as c
import json
from pathlib import Path
import subprocess
import tempfile
import time

root=Path(__file__).resolve().parents[1]
build=root/'build/desktop'
lib=c.CDLL(str(build/'relay/libheisha_noise_api.so'))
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
static char saved[1536];
bool panel_settings_relay_load(char *out,size_t cap){if(!saved[0]||strlen(saved)>=cap)return false;strcpy(out,saved);return true;}
bool panel_settings_relay_save(const char *text){if(strlen(text)>=sizeof(saved))return false;strcpy(saved,text);return true;}
int starts;
bool panel_remote_platform_start(void){++starts; return true;}
bool panel_relay_snapshot(uint64_t now,char *out,size_t cap){(void)now;const char *json="{\\\"type\\\":\\\"snapshot\\\"}";if(strlen(json)>=cap)return false;strcpy(out,json);return true;}
''')
 output=path/'remote.so'
 subprocess.run(['cc','-shared','-fPIC','-std=c11','-pthread','-Wall','-Wextra','-Werror','-I',str(root/'main'),'-I',str(root/'main/relay'),'-I',str(build/'_deps/panel_cjson-src'),
   str(root/'main/relay/panel_remote.c'),str(stub),str(build/'_deps/panel_cjson-src/cJSON.c'),'-L',str(build/'relay'),'-lheisha_noise_api','-Wl,-rpath,'+str(build/'relay'),'-o',str(output)],check=True)
 remote=c.CDLL(str(output))
 remote.panel_remote_enable.argtypes=[c.c_char_p];remote.panel_remote_enable.restype=c.c_bool
 remote.panel_remote_pair.argtypes=[c.c_void_p,c.c_size_t];remote.panel_remote_pair.restype=c.c_bool
 remote.panel_remote_next.argtypes=[c.c_void_p,c.c_size_t];remote.panel_remote_next.restype=c.c_size_t
 remote.panel_remote_receive.argtypes=[c.c_void_p,c.c_size_t]
 remote.panel_remote_approve.restype=c.c_bool;remote.panel_remote_remove.restype=c.c_bool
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
 phones=[]
 for index in range(3):
  assert remote.panel_remote_pair(out,768);qr=json.loads(out.value)
  private=(c.c_ubyte*32)();public=(c.c_ubyte*32)();assert lib.hn_keypair(private,public)==0
  sid=bytes([index+1])*16
  session=lib.hn_new(1,1,private,key(qr['key']),key(qr['secret']),c.c_char_p(sid));assert session
  sessions[sid]=session
  tx(packet(1,sid,bytes.fromhex(qr['ticket'])+write(session)))
  response=receive_for(sid);assert response[3]==2 and response[4:20]==sid
  assert lib.hn_read(session,c.c_char_p(response[20:]),len(response)-20)==0
  tx(packet(3,sid,write(session)))
  # Local approval is required before any telemetry is released.
  for _ in range(3):
   response=next_packet()
   assert not response or response[4:20]!=sid
  assert remote.panel_remote_approve(index)
  response=receive_for(sid);assert response[4:20]==sid and decrypt(session,response[20:])==b'ready'
  response=receive_for(sid);assert response[4:20]==sid and json.loads(decrypt(session,response[20:]))['type']=='snapshot'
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
 assert remote.panel_remote_disable()
 assert not remote.panel_remote_endpoint(out,768) and not next_packet()
 assert remote.panel_remote_enable(b'wss://relay.test')
 assert remote.panel_remote_endpoint(out,768)
 # Saved identities still authenticate after disabling and re-enabling.
 private,panel_key,_ = phones[0]
 sid=bytes([9])*16
 session=lib.hn_new(1,0,private,key(panel_key),None,c.c_char_p(sid));assert session
 sessions[sid]=session
 tx(packet(4,sid,write(session)))
 response=receive_for(sid);assert response[3]==5
 assert lib.hn_read(session,c.c_char_p(response[20:]),len(response)-20)==0
 assert decrypt(session,receive_for(sid)[20:])==b'ready'
 for session in sessions.values():lib.hn_free(session)
 for index in range(3):assert remote.panel_remote_remove(index)
 assert not remote.panel_remote_endpoint(out,768)
 assert remote.panel_remote_pair(out,768) and remote.panel_remote_endpoint(out,768)
 assert remote.panel_remote_disable() and not remote.panel_remote_endpoint(out,768)
 assert next_packet()==b''
print('Three independent Noise pairings, local approval, telemetry, reconnect and revocation passed.')
