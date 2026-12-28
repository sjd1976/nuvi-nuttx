package com.nuvinuttx.btproxy;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.nio.charset.StandardCharsets;

/**
 * The nuvi has no TLS.  Like the ESP32 bridge and btslip_proxy.py, answer
 * http://10.0.1.1/get?https://... with the body of that page (Webcams).
 * Listens on the loopback address only; SlipProxyEngine sends the nuvi's
 * connections to 10.0.1.1:80 here.
 */
final class HttpsRelay {
    static final String IP = "10.0.1.1";
    static final int PORT = 80;
    private static final int MAX_BODY = 4 << 20;
    private static final int TIMEOUT_MS = 10_000;

    private final ServerSocket server;

    HttpsRelay() throws IOException {
        server = new ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"));
        Thread t = new Thread(this::acceptLoop, "nuvi-https-relay");
        t.setDaemon(true);
        t.start();
    }

    InetSocketAddress address() {
        return new InetSocketAddress("127.0.0.1", server.getLocalPort());
    }

    void close() {
        try {
            server.close();
        } catch (IOException ignored) {
        }
    }

    private void acceptLoop() {
        while (!server.isClosed()) {
            try {
                Socket s = server.accept();
                Thread t = new Thread(() -> serve(s), "nuvi-https-get");
                t.setDaemon(true);
                t.start();
            } catch (IOException e) {
                return;
            }
        }
    }

    private static void serve(Socket s) {
        try (Socket sock = s) {
            sock.setSoTimeout(TIMEOUT_MS);
            String path = requestPath(sock.getInputStream());
            OutputStream out = sock.getOutputStream();
            if (path == null || !path.startsWith("/get?https://")) {
                head(out, 404);
                return;
            }
            fetch(path.substring(5), out);
        } catch (IOException ignored) {
        }
    }

    /** Path of a GET request; reads to the end of the header. */
    private static String requestPath(InputStream in) throws IOException {
        StringBuilder sb = new StringBuilder();
        int c;
        while (sb.length() < 4096 && sb.indexOf("\r\n\r\n", Math.max(0, sb.length() - 4)) < 0
                && (c = in.read()) >= 0) {
            sb.append((char) c);
        }
        String[] w = sb.toString().split("[ \r\n]", 3);
        return w.length == 3 && w[0].equals("GET") ? w[1] : null;
    }

    private static void fetch(String url, OutputStream out) throws IOException {
        HttpURLConnection c = null;
        boolean started = false;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(TIMEOUT_MS);
            c.setReadTimeout(TIMEOUT_MS);
            c.setUseCaches(false);
            c.setRequestProperty("User-Agent", "nuvi-bridge");
            int status = c.getResponseCode();
            if (status != 200) {
                started = true;
                head(out, status);
                return;
            }
            try (InputStream in = c.getInputStream()) {
                byte[] buf = new byte[4096];
                int total = 0;
                int n;
                started = true;
                head(out, status);
                while (total < MAX_BODY && (n = in.read(buf)) > 0) {
                    out.write(buf, 0, n);
                    total += n;
                }
                out.flush();
            }
        } catch (IOException | RuntimeException e) {
            if (!started) {
                head(out, 502);
            }
        } finally {
            if (c != null) {
                c.disconnect();
            }
        }
    }

    private static void head(OutputStream out, int status) throws IOException {
        out.write(("HTTP/1.0 " + status + " Relay\r\nConnection: close\r\n\r\n")
                .getBytes(StandardCharsets.US_ASCII));
    }
}
