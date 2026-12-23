package org.heisha.panel;

import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/** A bounded, read-only LAN endpoint. LVGL stays on Android's UI thread. */
final class ScreenshotServer implements AutoCloseable {
    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean closed;
    private ServerSocket listener;
    private Socket active;

    void start() {
        Thread thread = new Thread(this::run, "panel-screenshot");
        thread.setDaemon(true);
        thread.start();
    }

    private void run() {
        try (ServerSocket server = new ServerSocket(8080, 2)) {
            synchronized (this) {
                if (closed) return;
                listener = server;
            }
            while (!closed) {
                try (Socket socket = server.accept()) {
                    synchronized (this) {
                        if (closed) break;
                        active = socket;
                    }
                    socket.setSoTimeout(2000);
                    // A client that stops reading must not hold the endpoint indefinitely.
                    Runnable timeout = () -> closeSocket(socket);
                    ui.postDelayed(timeout, 5000);
                    try { handle(socket); }
                    finally {
                        ui.removeCallbacks(timeout);
                        synchronized (this) { active = null; }
                    }
                } catch (IOException error) {
                    if (!closed) Log.w("HeishaScreenshot", "Screenshot request ended before completion");
                }
            }
        } catch (IOException error) {
            if (!closed) Log.e("HeishaScreenshot", "Cannot listen on screenshot port 8080");
        }
    }

    private void handle(Socket socket) throws IOException {
        BufferedInputStream input = new BufferedInputStream(socket.getInputStream());
        StringBuilder headers = new StringBuilder();
        boolean complete = false;
        for (int i = 0; i < 4096; ++i) {
            int ch = input.read();
            if (ch < 0) return;
            if (ch == 0 || ch > 127) break;
            headers.append((char)ch);
            int n = headers.length();
            if (n >= 4 && headers.substring(n - 4).equals("\r\n\r\n")) {
                complete = true;
                break;
            }
        }
        if (!complete) { reply(socket, 400, "Bad Request", "Invalid or oversized headers."); return; }
        String[] request = headers.substring(0, headers.indexOf("\r\n")).split(" ", -1);
        if (request.length != 3 || (!request[2].equals("HTTP/1.1") && !request[2].equals("HTTP/1.0"))) {
            reply(socket, 400, "Bad Request", "Invalid request."); return;
        }
        if (!request[1].equals("/api/screenshot")) { reply(socket, 404, "Not Found", "Unknown endpoint."); return; }
        if (!request[0].equals("GET")) { reply(socket, 405, "Method Not Allowed", "Use GET."); return; }
        CountDownLatch ready = new CountDownLatch(1);
        AtomicReference<byte[]> image = new AtomicReference<>();
        AtomicBoolean expired = new AtomicBoolean();
        Runnable capture = () -> {
            if (!expired.get() && !closed) image.set(Panel.screenshot());
            ready.countDown();
        };
        ui.post(capture);
        try {
            if (!ready.await(2, TimeUnit.SECONDS)) {
                expired.set(true);
                ui.removeCallbacks(capture);
                reply(socket, 503, "Service Unavailable", "Display busy. Try again."); return;
            }
        } catch (InterruptedException error) {
            expired.set(true);
            ui.removeCallbacks(capture);
            Thread.currentThread().interrupt();
            return;
        }
        byte[] bytes = image.get();
        if (bytes == null) { reply(socket, 503, "Service Unavailable", "Screenshot unavailable."); return; }
        send(socket, 200, "OK", "image/bmp", bytes);
    }

    private static void reply(Socket socket, int code, String status, String message) throws IOException {
        send(socket, code, status, "text/plain; charset=utf-8", message.getBytes(StandardCharsets.UTF_8));
    }
    private static void send(Socket socket, int code, String status, String type, byte[] bytes) throws IOException {
        OutputStream output = socket.getOutputStream();
        String headers = "HTTP/1.1 " + code + " " + status + "\r\nContent-Type: " + type +
            "\r\nContent-Length: " + bytes.length + "\r\nCache-Control: no-store" +
            "\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n";
        output.write(headers.getBytes(StandardCharsets.US_ASCII));
        output.write(bytes);
        output.flush();
    }
    private static void closeSocket(Socket socket) {
        try { socket.close(); } catch (IOException ignored) { }
    }
    @Override public synchronized void close() {
        closed = true;
        if (active != null) closeSocket(active);
        if (listener != null) {
            try { listener.close(); } catch (IOException ignored) { }
        }
    }
}
