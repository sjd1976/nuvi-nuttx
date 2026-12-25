package com.nuvinuttx.btproxy;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PipedInputStream;
import java.io.PipedOutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Host-side unit test for SlipProxyEngine (runs on standard JDK, no Android SDK needed).
 */
public class SlipProxyEngineTest {
    private static byte[] readNextSlip(InputStream in, SlipProxyEngine.SlipDecoder dec, long timeoutMs)
            throws IOException {
        long deadline = System.currentTimeMillis() + timeoutMs;
        byte[] tmp = new byte[1024];
        while (System.currentTimeMillis() < deadline) {
            if (in.available() > 0) {
                int n = in.read(tmp, 0, Math.min(tmp.length, in.available()));
                if (n > 0) {
                    List<byte[]> pkts = dec.feed(tmp, n);
                    if (!pkts.isEmpty()) {
                        return pkts.get(0);
                    }
                }
            } else {
                try {
                    Thread.sleep(5);
                } catch (InterruptedException ignored) {
                }
            }
        }
        throw new IOException("Timed out waiting for SLIP packet");
    }

    private static void drainFrames(List<byte[]> q, InputStream in, SlipProxyEngine.SlipDecoder dec, long timeoutMs)
            throws IOException {
        long deadline = System.currentTimeMillis() + timeoutMs;
        byte[] tmp = new byte[1024];
        while (q.isEmpty() && System.currentTimeMillis() < deadline) {
            if (in.available() > 0) {
                int n = in.read(tmp, 0, Math.min(tmp.length, in.available()));
                if (n > 0) {
                    q.addAll(dec.feed(tmp, n));
                }
            } else {
                try {
                    Thread.sleep(5);
                } catch (InterruptedException ignored) {
                }
            }
        }
        if (q.isEmpty()) {
            throw new IOException("Timed out waiting for SLIP packet");
        }
    }

    private static void check(boolean cond, String msg) {
        if (!cond) {
            throw new AssertionError("FAIL: " + msg);
        }
    }

    public static void main(String[] args) throws Exception {
        // 1. SLIP encode/decode round-trip
        byte[] raw = new byte[] {
                0x01, (byte) 0xC0, 0x02, (byte) 0xDB, (byte) 0xDC, (byte) 0xDD, (byte) 0xC0, 0x7F
        };
        byte[] enc = SlipProxyEngine.slipEncode(raw);
        SlipProxyEngine.SlipDecoder d0 = new SlipProxyEngine.SlipDecoder(256);
        List<byte[]> decoded = d0.feed(enc, enc.length);
        check(decoded.size() == 1 && Arrays.equals(decoded.get(0), raw), "SLIP round-trip");
        System.out.println("PASS 1/5: SLIP encode/decode round-trip");

        // Spin up SlipProxyEngine over piped streams
        PipedInputStream engineIn = new PipedInputStream(16384);
        PipedOutputStream peerOut = new PipedOutputStream(engineIn);
        PipedInputStream peerIn = new PipedInputStream(16384);
        PipedOutputStream engineOut = new PipedOutputStream(peerIn);

        SlipProxyEngine engine = new SlipProxyEngine(
                engineIn, engineOut, "10.0.0.1", "10.0.0.2", "127.0.0.1", 0, null, null);
        engine.setPacingEnabled(false);
        Thread t = new Thread(() -> {
            try {
                engine.run();
            } catch (IOException ignored) {
            }
        }, "engine");
        t.start();

        // Wait for SSH ServerSocket bind
        int sshPort = -1;
        for (int i = 0; i < 100 && sshPort <= 0; i++) {
            sshPort = engine.getBoundSshPort();
            Thread.sleep(10);
        }
        check(sshPort > 0, "SSH listener bound");

        byte[] peerIp = InetAddress.getByName("10.0.0.2").getAddress();
        byte[] gwIp = InetAddress.getByName("10.0.0.1").getAddress();
        byte[] loIp = InetAddress.getByName("127.0.0.1").getAddress();
        SlipProxyEngine.SlipDecoder pdec = new SlipProxyEngine.SlipDecoder(2048);
        List<byte[]> q = new java.util.ArrayList<>();

        try {
            // 2. ICMP Echo Request -> Echo Reply
            byte[] rest = new byte[] { 0x12, 0x34, 0x00, 0x01 };
            byte[] body = "hello-icmp".getBytes(StandardCharsets.US_ASCII);
            byte[] req = SlipProxyEngine.buildIpv4(
                    peerIp, gwIp, SlipProxyEngine.PROTO_ICMP,
                    SlipProxyEngine.buildIcmp(8, 0, rest, body), 1);
            peerOut.write(SlipProxyEngine.slipEncode(req));
            peerOut.flush();
            drainFrames(q, peerIn, pdec, 2000);
            byte[] rep = q.remove(0);
            check((rep[9] & 0xFF) == SlipProxyEngine.PROTO_ICMP, "ICMP proto");
            check(SlipProxyEngine.inetChecksum(rep, 0, 20) == 0, "ICMP IP csum");
            check((rep[20] & 0xFF) == 0 && (rep[21] & 0xFF) == 0, "ICMP echo reply type");
            check(SlipProxyEngine.inetChecksum(rep, 20, rep.length - 20) == 0, "ICMP csum");
            check(Arrays.equals(Arrays.copyOfRange(rep, 28, rep.length), body), "ICMP payload");
            System.out.println("PASS 2/5: ICMP echo reply");

            // 3. UDP NAT round-trip
            try (DatagramSocket udpSrv = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"))) {
                udpSrv.setSoTimeout(2000);
                int udpPort = udpSrv.getLocalPort();
                Thread ut = new Thread(() -> {
                    try {
                        byte[] buf = new byte[256];
                        DatagramPacket dp = new DatagramPacket(buf, buf.length);
                        udpSrv.receive(dp);
                        byte[] out = ("ECHO:" + new String(dp.getData(), 0, dp.getLength(), StandardCharsets.US_ASCII))
                                .getBytes(StandardCharsets.US_ASCII);
                        udpSrv.send(new DatagramPacket(out, out.length, dp.getAddress(), dp.getPort()));
                    } catch (IOException ignored) {
                    }
                });
                ut.start();
                byte[] udata = "dns-query".getBytes(StandardCharsets.US_ASCII);
                byte[] upkt = SlipProxyEngine.buildIpv4(
                        peerIp, loIp, SlipProxyEngine.PROTO_UDP,
                        SlipProxyEngine.buildUdp(peerIp, loIp, 50001, udpPort, udata), 2);
                peerOut.write(SlipProxyEngine.slipEncode(upkt));
                peerOut.flush();
                drainFrames(q, peerIn, pdec, 2000);
                byte[] urep = q.remove(0);
                check((urep[9] & 0xFF) == SlipProxyEngine.PROTO_UDP, "UDP proto");
                check(SlipProxyEngine.getU16(urep, 20) == udpPort, "UDP sport");
                check(SlipProxyEngine.getU16(urep, 22) == 50001, "UDP dport");
                String ustr = new String(urep, 28, urep.length - 28, StandardCharsets.US_ASCII);
                check("ECHO:dns-query".equals(ustr), "UDP echo payload: " + ustr);
                ut.join(2000);
            }
            System.out.println("PASS 3/5: UDP NAT round-trip");

            // 4. Outbound TCP (simulated 1390 -> loopback HTTP server)
            try (ServerSocket httpSrv = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))) {
                httpSrv.setSoTimeout(3000);
                int httpPort = httpSrv.getLocalPort();
                Thread ht = new Thread(() -> {
                    try (Socket s = httpSrv.accept()) {
                        s.setSoTimeout(2000);
                        byte[] buf = new byte[256];
                        int n = s.getInputStream().read(buf);
                        if (n > 0) {
                            s.getOutputStream().write("HTTP/1.0 200 OK\r\n\r\nWX=46F".getBytes(StandardCharsets.US_ASCII));
                            s.getOutputStream().flush();
                        }
                    } catch (IOException ignored) {
                    }
                });
                ht.start();

                long peerSeq = 1000;
                byte[] syn = SlipProxyEngine.buildTcp(peerIp, loIp, 51000, httpPort, peerSeq, 0,
                        SlipProxyEngine.TCP_SYN, 3072, null, new byte[] { 2, 4, 2, 0 });
                peerOut.write(SlipProxyEngine.slipEncode(
                        SlipProxyEngine.buildIpv4(peerIp, loIp, SlipProxyEngine.PROTO_TCP, syn, 3)));
                peerOut.flush();
                drainFrames(q, peerIn, pdec, 2000);
                byte[] synAckPkt = q.remove(0);
                int flags = synAckPkt[33] & 0xFF;
                check((flags & (SlipProxyEngine.TCP_SYN | SlipProxyEngine.TCP_ACK))
                        == (SlipProxyEngine.TCP_SYN | SlipProxyEngine.TCP_ACK), "out TCP SYN-ACK");
                long srvSeq = SlipProxyEngine.getU32(synAckPkt, 24);
                peerSeq++;
                long ackForSrv = srvSeq + 1;

                // Send ACK + HTTP GET
                byte[] get = "GET / HTTP/1.0\r\n\r\n".getBytes(StandardCharsets.US_ASCII);
                byte[] getSeg = SlipProxyEngine.buildTcp(peerIp, loIp, 51000, httpPort, peerSeq, ackForSrv,
                        SlipProxyEngine.TCP_ACK | SlipProxyEngine.TCP_PSH, 3072, get, null);
                peerOut.write(SlipProxyEngine.slipEncode(
                        SlipProxyEngine.buildIpv4(peerIp, loIp, SlipProxyEngine.PROTO_TCP, getSeg, 4)));
                peerOut.flush();
                peerSeq += get.length;

                StringBuilder bodyOut = new StringBuilder();
                boolean gotFin = false;
                long deadline = System.currentTimeMillis() + 3000;
                while (!gotFin && System.currentTimeMillis() < deadline) {
                    if (q.isEmpty()) {
                        drainFrames(q, peerIn, pdec, 1000);
                    }
                    byte[] pkt = q.remove(0);
                    int off = 20 + (((pkt[32] & 0xFF) >> 4) * 4);
                    int f = pkt[33] & 0xFF;
                    long segSeq = SlipProxyEngine.getU32(pkt, 24);
                    int dlen = pkt.length - off;
                    if (dlen > 0) {
                        bodyOut.append(new String(pkt, off, dlen, StandardCharsets.US_ASCII));
                        ackForSrv = segSeq + dlen;
                    }
                    if ((f & SlipProxyEngine.TCP_FIN) != 0) {
                        ackForSrv = Math.max(ackForSrv, segSeq + dlen) + 1;
                        gotFin = true;
                    }
                    if (dlen > 0 || (f & SlipProxyEngine.TCP_FIN) != 0) {
                        byte[] ack = SlipProxyEngine.buildTcp(peerIp, loIp, 51000, httpPort, peerSeq, ackForSrv,
                                SlipProxyEngine.TCP_ACK | (gotFin ? SlipProxyEngine.TCP_FIN : 0), 3072, null, null);
                        peerOut.write(SlipProxyEngine.slipEncode(
                                SlipProxyEngine.buildIpv4(peerIp, loIp, SlipProxyEngine.PROTO_TCP, ack, 5)));
                        peerOut.flush();
                    }
                }
                check(bodyOut.toString().contains("WX=46F"), "out TCP HTTP body: " + bodyOut);
                ht.join(2000);
            }
            System.out.println("PASS 4/5: Outbound TCP HTTP proxy");

            // 5. Inbound SSH port-forward (client -> ServerSocket -> 10.0.0.2:22)
            AtomicBoolean clientOk = new AtomicBoolean(false);
            final int targetPort = sshPort;
            Thread ct = new Thread(() -> {
                try (Socket cs = new Socket("127.0.0.1", targetPort)) {
                    cs.setSoTimeout(3000);
                    cs.getOutputStream().write("SSH-2.0-Test\n".getBytes(StandardCharsets.US_ASCII));
                    cs.getOutputStream().flush();
                    byte[] buf = new byte[64];
                    int n = cs.getInputStream().read(buf);
                    String resp = n > 0 ? new String(buf, 0, n, StandardCharsets.US_ASCII) : "";
                    clientOk.set("SSH-2.0-Dropbear\n".equals(resp));
                } catch (IOException ignored) {
                }
            });
            ct.start();

            byte[] inSyn = null;
            long synDl = System.currentTimeMillis() + 3000;
            while (inSyn == null && System.currentTimeMillis() < synDl) {
                if (q.isEmpty()) {
                    drainFrames(q, peerIn, pdec, 1000);
                }
                byte[] cand = q.remove(0);
                if (cand.length >= 40 && (cand[9] & 0xFF) == SlipProxyEngine.PROTO_TCP
                        && SlipProxyEngine.getU16(cand, 22) == 22
                        && (cand[33] & SlipProxyEngine.TCP_SYN) != 0) {
                    inSyn = cand;
                }
            }
            check(inSyn != null, "in TCP SYN received");
            int eport = SlipProxyEngine.getU16(inSyn, 20);
            long hostSeq = SlipProxyEngine.getU32(inSyn, 24);
            long dSeq = 2000;
            byte[] dSynAck = SlipProxyEngine.buildTcp(peerIp, gwIp, 22, eport, dSeq, hostSeq + 1,
                    SlipProxyEngine.TCP_SYN | SlipProxyEngine.TCP_ACK, 3072, null, new byte[] { 2, 4, 2, 0 });
            peerOut.write(SlipProxyEngine.slipEncode(
                    SlipProxyEngine.buildIpv4(peerIp, gwIp, SlipProxyEngine.PROTO_TCP, dSynAck, 6)));
            peerOut.flush();
            dSeq++;

            // Expect ACK + SSH banner from client
            StringBuilder gotClient = new StringBuilder();
            long dl = System.currentTimeMillis() + 3000;
            long expectedHostAck = hostSeq + 1;
            while (!gotClient.toString().contains("SSH-2.0-Test\n") && System.currentTimeMillis() < dl) {
                if (q.isEmpty()) {
                    drainFrames(q, peerIn, pdec, 1000);
                }
                byte[] pkt = q.remove(0);
                int off = 20 + (((pkt[32] & 0xFF) >> 4) * 4);
                int dlen = pkt.length - off;
                if (dlen > 0) {
                    gotClient.append(new String(pkt, off, dlen, StandardCharsets.US_ASCII));
                    expectedHostAck = SlipProxyEngine.getU32(pkt, 24) + dlen;
                }
            }
            check(gotClient.toString().contains("SSH-2.0-Test\n"), "in TCP got client banner");

            byte[] banner = "SSH-2.0-Dropbear\n".getBytes(StandardCharsets.US_ASCII);
            byte[] dData = SlipProxyEngine.buildTcp(peerIp, gwIp, 22, eport, dSeq, expectedHostAck,
                    SlipProxyEngine.TCP_ACK | SlipProxyEngine.TCP_PSH, 3072, banner, null);
            peerOut.write(SlipProxyEngine.slipEncode(
                    SlipProxyEngine.buildIpv4(peerIp, gwIp, SlipProxyEngine.PROTO_TCP, dData, 7)));
            peerOut.flush();
            dSeq += banner.length;

            ct.join(3000);
            check(clientOk.get(), "in TCP client received banner");
            System.out.println("PASS 5/5: Inbound SSH port-forward");
        } finally {
            engine.stop();
            t.join(2000);
        }
        System.out.println("ALL 5 JAVA TESTS PASSED");
    }
}
