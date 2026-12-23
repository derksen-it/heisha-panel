#!/usr/bin/env python3
"""Exercise the actual tablet HTTP handler with host UI-thread stubs.

Uses loopback ephemeral sockets, no Android device, GUI or heat pump.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='heisha-tablet-http-') as folder:
    work = Path(folder)
    files = {
        'android/os/Looper.java': 'package android.os; public class Looper { public static Looper getMainLooper(){return new Looper();} }',
        'android/os/Handler.java': '''package android.os;
import java.util.concurrent.*;
public class Handler {
 private static final ScheduledExecutorService ui=Executors.newSingleThreadScheduledExecutor(r->{Thread t=new Thread(r,"test-ui");t.setDaemon(true);return t;});
 public Handler(Looper looper){}
 public boolean post(Runnable r){ui.execute(r);return true;}
 public void removeCallbacks(Runnable r){}
 public boolean postDelayed(Runnable r,long delay){ui.schedule(r,delay,TimeUnit.MILLISECONDS);return true;}
}''',
        'android/util/Log.java': 'package android.util; public class Log { public static int w(String t,String m){return 0;} public static int e(String t,String m){return 0;} }',
        'org/heisha/panel/Panel.java': '''package org.heisha.panel;
public class Panel {
 static volatile boolean unavailable;
 static byte[] screenshot(){
  if(!Thread.currentThread().getName().equals("test-ui"))throw new AssertionError("LVGL accessed off UI thread");
  return unavailable?null:new byte[]{66,77,1,2,3};
 }
}''',
        'org/heisha/panel/Probe.java': '''package org.heisha.panel;
import java.net.*;import java.io.*;import java.lang.reflect.*;import java.nio.charset.StandardCharsets;
public class Probe {
 public static void main(String[] args)throws Exception {
  ScreenshotServer server=new ScreenshotServer();
  Method handle=ScreenshotServer.class.getDeclaredMethod("handle",Socket.class);handle.setAccessible(true);
  check(server,handle,"GET /api/screenshot HTTP/1.1\\r\\nHost: local\\r\\n\\r\\n",200,"image/bmp");
  check(server,handle,"POST /api/screenshot HTTP/1.1\\r\\n\\r\\n",405,"text/plain");
  check(server,handle,"GET /unknown HTTP/1.1\\r\\n\\r\\n",404,"text/plain");
  check(server,handle,"GET /api/screenshot HTTP/1.1\\r\\nX: "+"a".repeat(4100)+"\\r\\n\\r\\n",400,"text/plain");
  Panel.unavailable=true;
  check(server,handle,"GET /api/screenshot HTTP/1.0\\r\\n\\r\\n",503,"text/plain");
  server.close();
  System.out.println("Tablet screenshot HTTP: GET, UI-thread capture, 400/404/405/503 and no-store passed.");
 }
 static void check(ScreenshotServer server,Method handle,String request,int expected,String type)throws Exception {
  try(ServerSocket listener=new ServerSocket(0,1,InetAddress.getLoopbackAddress());Socket client=new Socket(InetAddress.getLoopbackAddress(),listener.getLocalPort());Socket peer=listener.accept()){
   client.setSoTimeout(3000);
   client.getOutputStream().write(request.getBytes(StandardCharsets.US_ASCII));client.getOutputStream().flush();
   handle.invoke(server,peer);peer.shutdownOutput();
   byte[] response=client.getInputStream().readAllBytes();String text=new String(response,StandardCharsets.ISO_8859_1);
   if(!text.startsWith("HTTP/1.1 "+expected+" ")||!text.contains("Content-Type: "+type)||!text.contains("Cache-Control: no-store")||!text.contains("Connection: close"))throw new AssertionError("Invalid screenshot response");
   if(expected==200&&!text.endsWith("BM\\u0001\\u0002\\u0003"))throw new AssertionError("Missing image body");
  }
 }
}''',
    }
    for name, body in files.items():
        path = work / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(body)
    sources = [str(work / name) for name in files]
    subprocess.run(['javac', '--release', '11', '-d', str(work), *sources,
                    str(root / 'targets/android/java/ScreenshotServer.java')], check=True)
    subprocess.run(['java', '-cp', str(work), 'org.heisha.panel.Probe'], check=True, timeout=15)
