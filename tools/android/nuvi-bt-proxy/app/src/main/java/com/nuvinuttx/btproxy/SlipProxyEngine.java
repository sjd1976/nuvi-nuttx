package com.nuvinuttx.btproxy;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.security.SecureRandom;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Deque;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Pure-Java userspace SLIP router/NAT + SSH port-forwarder over a byte stream
 * (Bluetooth Classic SPP RFCOMM on Android, or piped streams in host tests).
 *
 * Mirrors tools/nuvi1390/btslip_proxy.py:
 *   - RFC 1055 SLIP encode/decode with gentle pacing (96 B chunks, 8 ms gap)
 *   - IPv4 + ICMP echo responder and optional ping()
 *   - UDP NAT (with optional DNS port-53 redirect to phone's real DNS server)
 *   - Minimal RFC 793 TCP proxy (MSS=512, rcv wnd=3072, max inflight=2048)
 *       * Outbound: 1390 -> internet (HTTP, weather, APIs)
 *       * Inbound:  ServerSocket(sshListenPort) -> 10.0.0.2:22 (SSH)
 */
public class SlipProxyEngine {
    public static final int SLIP_END = 0xC0;
    public static final int SLIP_ESC = 0xDB;
    public static final int SLIP_ESC_END = 0xDC;
    public static final int SLIP_ESC_ESC = 0xDD;

    public static final int PROTO_ICMP = 1;
    public static final int PROTO_TCP = 6;
    public static final int PROTO_UDP = 17;

    public static final int TCP_FIN = 0x01;
    public static final int TCP_SYN = 0x02;
    public static final int TCP_RST = 0x04;
    public static final int TCP_PSH = 0x08;
    public static final int TCP_ACK = 0x10;

    public static final int TCP_MSS = 512;
    public static final int TCP_RECV_WND = 3072;
    public static final int TCP_MAX_INFLIGHT = 2048;
    private static final long TCP_RETX_MS = 1500;
    private static final int TCP_MAX_RETX = 10;
    private static final long TCP_IDLE_MS = 300_000;
    private static final long TCP_CONNECT_MS = 15_000;
    private static final long UDP_IDLE_MS = 30_000;
    private static final int SLIP_WRITE_CHUNK = 96;
    private static final long SLIP_CHUNK_DELAY_MS = 8;

    public interface StatsListener {
        void onEvent(String message);
        void onStats(long rxPkts, long txPkts, long rxBytes, long txBytes, int activeTcp, int activeUdp);
    }

    private final InputStream in;
    private final OutputStream out;
    private final byte[] localIp;
    private final byte[] peerIp;
    private final String localIpStr;
    private final String peerIpStr;
    private final int sshListenPort;
    private final String sshBindHost;
    private volatile String dnsServer;
    private volatile boolean pacingEnabled = true;
    private final StatsListener listener;

    private final AtomicBoolean running = new AtomicBoolean(false);
    private final AtomicLong rxPkts = new AtomicLong();
    private final AtomicLong txPkts = new AtomicLong();
    private final AtomicLong rxBytes = new AtomicLong();
    private final AtomicLong txBytes = new AtomicLong();

    private final SecureRandom rng = new SecureRandom();
    private final SlipDecoder decoder = new SlipDecoder(2048);
    private final Deque<byte[]> txQueue = new ArrayDeque<>();
    private final Object txLock = new Object();
    private Thread readerThread;
    private Thread writerThread;

    private int ipId = 1;
    private int nextEphemPort = 40000;
    private int pingId = 0x1390;
    private int pingSeq = 0;
    private final Map<Integer, Long> pingSentMs = new HashMap<>();

    private Selector selector;
    private ServerSocketChannel sshServer;
    private HttpsRelay httpsRelay;
    private final Map<FlowKey, UdpEntry> udpMap = new HashMap<>();
    private final Map<FlowKey, TcpConn> tcpMap = new HashMap<>();

    public SlipProxyEngine(
            InputStream in,
            OutputStream out,
            String localIp,
            String peerIp,
            String sshBindHost,
            int sshListenPort,
            String dnsServer,
            StatsListener listener) throws IOException {
        this.in = in;
        this.out = out;
        this.localIpStr = localIp;
        this.peerIpStr = peerIp;
        this.localIp = InetAddress.getByName(localIp).getAddress();
        this.peerIp = InetAddress.getByName(peerIp).getAddress();
        this.sshBindHost = sshBindHost;
        this.sshListenPort = sshListenPort;
        this.dnsServer = dnsServer;
        this.listener = listener;
    }

    public void setDnsServer(String dnsServer) {
        this.dnsServer = dnsServer;
    }

    public void setPacingEnabled(boolean enabled) {
        this.pacingEnabled = enabled;
    }

    public int getBoundSshPort() {
        if (sshServer != null && sshServer.socket() != null) {
            return sshServer.socket().getLocalPort();
        }
        return -1;
    }

    public void stop() {
        running.set(false);
        if (selector != null) {
            selector.wakeup();
        }
        try {
            in.close();
        } catch (IOException ignored) {
        }
        try {
            out.close();
        } catch (IOException ignored) {
        }
    }

    public void sendPing() {
        pingSeq = (pingSeq + 1) & 0xFFFF;
        long now = System.currentTimeMillis();
        synchronized (pingSentMs) {
            pingSentMs.put(pingSeq, now);
        }
        byte[] rest = new byte[4];
        putU16(rest, 0, pingId);
        putU16(rest, 2, pingSeq);
        byte[] payload = "nuvi1390-android-proxy".getBytes();
        sendIp(localIp, peerIp, PROTO_ICMP, buildIcmp(8, 0, rest, payload));
    }

    private void emit(String msg) {
        if (listener != null) {
            listener.onEvent(msg);
        }
    }

    private void emitStats() {
        if (listener != null) {
            listener.onStats(
                    rxPkts.get(), txPkts.get(), rxBytes.get(), txBytes.get(),
                    tcpMap.size(), udpMap.size());
        }
    }

    public void run() throws IOException {
        running.set(true);
        selector = Selector.open();

        if (sshListenPort >= 0) {
            sshServer = ServerSocketChannel.open();
            sshServer.configureBlocking(false);
            ServerSocket ss = sshServer.socket();
            ss.setReuseAddress(true);
            ss.bind(new InetSocketAddress(sshBindHost, sshListenPort));
            sshServer.register(selector, SelectionKey.OP_ACCEPT);
            emit("SSH forward listening on " + sshBindHost + ":" + ss.getLocalPort()
                    + " -> " + peerIpStr + ":22");
        }

        final Deque<byte[]> rxFrames = new ArrayDeque<>();
        readerThread = new Thread(() -> {
            byte[] buf = new byte[4096];
            try {
                while (running.get()) {
                    int n = in.read(buf);
                    if (n < 0) {
                        emit("Link closed by peer");
                        break;
                    }
                    if (n > 0) {
                        rxBytes.addAndGet(n);
                        List<byte[]> pkts;
                        synchronized (decoder) {
                            pkts = decoder.feed(buf, n);
                        }
                        if (!pkts.isEmpty()) {
                            synchronized (rxFrames) {
                                rxFrames.addAll(pkts);
                            }
                            selector.wakeup();
                        }
                    }
                }
            } catch (IOException e) {
                if (running.get()) {
                    emit("Link read error: " + e.getMessage());
                }
            } finally {
                running.set(false);
                selector.wakeup();
            }
        }, "slip-rx");
        readerThread.setDaemon(true);
        readerThread.start();

        writerThread = new Thread(() -> {
            try {
                while (running.get()) {
                    byte[] frame;
                    synchronized (txLock) {
                        while (txQueue.isEmpty() && running.get()) {
                            try {
                                txLock.wait(200);
                            } catch (InterruptedException ignored) {
                            }
                        }
                        frame = txQueue.pollFirst();
                    }
                    if (frame == null) {
                        continue;
                    }
                    int off = 0;
                    while (off < frame.length && running.get()) {
                        int n = pacingEnabled
                                ? Math.min(SLIP_WRITE_CHUNK, frame.length - off)
                                : (frame.length - off);
                        out.write(frame, off, n);
                        out.flush();
                        txBytes.addAndGet(n);
                        off += n;
                        if (pacingEnabled && (off < frame.length || !txQueue.isEmpty())) {
                            try {
                                Thread.sleep(SLIP_CHUNK_DELAY_MS);
                            } catch (InterruptedException ignored) {
                            }
                        }
                    }
                }
            } catch (IOException e) {
                if (running.get()) {
                    emit("Link write error: " + e.getMessage());
                }
            } finally {
                running.set(false);
                selector.wakeup();
            }
        }, "slip-tx");
        writerThread.setDaemon(true);
        writerThread.start();

        long lastTimer = System.currentTimeMillis();
        long lastStats = lastTimer;
        ByteBuffer ioBuf = ByteBuffer.allocate(2048);

        try {
            while (running.get()) {
                selector.select(50);

                // Drain received SLIP frames
                while (true) {
                    byte[] pkt;
                    synchronized (rxFrames) {
                        pkt = rxFrames.pollFirst();
                    }
                    if (pkt == null) {
                        break;
                    }
                    handleSlipPacket(pkt);
                }

                long now = System.currentTimeMillis();

                Iterator<SelectionKey> it = selector.selectedKeys().iterator();
                while (it.hasNext()) {
                    SelectionKey key = it.next();
                    it.remove();
                    if (!key.isValid()) {
                        continue;
                    }
                    Object att = key.attachment();
                    if (key.isAcceptable() && key.channel() == sshServer) {
                        acceptSshClient(now);
                    } else if (att instanceof UdpEntry) {
                        UdpEntry u = (UdpEntry) att;
                        if (key.isReadable()) {
                            readUdp(u, ioBuf, now);
                        }
                    } else if (att instanceof TcpConn) {
                        TcpConn c = (TcpConn) att;
                        if (key.isConnectable()) {
                            finishOutboundConnect(c);
                        } else if (key.isReadable()) {
                            readHostTcp(c, ioBuf, now);
                        }
                    }
                }

                if (now - lastTimer >= 250) {
                    checkTimers(now);
                    lastTimer = now;
                }
                if (now - lastStats >= 1000) {
                    emitStats();
                    lastStats = now;
                }
            }
        } finally {
            running.set(false);
            synchronized (txLock) {
                txLock.notifyAll();
            }
            for (TcpConn c : new ArrayList<>(tcpMap.values())) {
                closeTcp(c, false);
            }
            for (UdpEntry u : new ArrayList<>(udpMap.values())) {
                closeUdp(u);
            }
            if (httpsRelay != null) {
                httpsRelay.close();
                httpsRelay = null;
            }
            if (sshServer != null) {
                try {
                    sshServer.close();
                } catch (IOException ignored) {
                }
            }
            try {
                selector.close();
            } catch (IOException ignored) {
            }
            emitStats();
        }
    }

    private void enqueueRaw(byte[] data) {
        synchronized (txLock) {
            txQueue.addLast(data);
            txLock.notify();
        }
    }

    private void sendIp(byte[] srcIp, byte[] dstIp, int proto, byte[] payload) {
        ipId = (ipId + 1) & 0xFFFF;
        byte[] pkt = buildIpv4(srcIp, dstIp, proto, payload, ipId);
        enqueueRaw(slipEncode(pkt));
        txPkts.incrementAndGet();
    }

    private void sendTcpRst(byte[] srcIp, int sport, int dport, long seq, long ack, boolean withAck) {
        int flags = TCP_RST | (withAck ? TCP_ACK : 0);
        byte[] seg = buildTcp(srcIp, peerIp, sport, dport, seq, withAck ? ack : 0, flags, 0, null, null);
        sendIp(srcIp, peerIp, PROTO_TCP, seg);
    }

    private void sendTcpSeg(TcpConn c, int flags, long seq, byte[] payload, byte[] options) {
        byte[] seg = buildTcp(
                c.key.remoteIp, peerIp,
                c.key.remotePort, c.key.peerPort,
                seq, c.rcvNxt, flags, TCP_RECV_WND,
                payload, options);
        sendIp(c.key.remoteIp, peerIp, PROTO_TCP, seg);
        c.lastTxMs = System.currentTimeMillis();
    }

    private static byte[] mssOption(int mss) {
        return new byte[] { 2, 4, (byte) ((mss >> 8) & 0xFF), (byte) (mss & 0xFF) };
    }

    private void handleSlipPacket(byte[] pkt) {
        if (pkt.length < 20) {
            return;
        }
        int vhl = pkt[0] & 0xFF;
        if ((vhl >> 4) != 4) {
            return;
        }
        int ihl = (vhl & 0x0F) * 4;
        if (ihl < 20 || pkt.length < ihl) {
            return;
        }
        int totalLen = getU16(pkt, 2);
        if (totalLen < ihl || totalLen > pkt.length) {
            return;
        }
        if (inetChecksum(pkt, 0, ihl) != 0) {
            return;
        }
        int proto = pkt[9] & 0xFF;
        byte[] srcIp = Arrays.copyOfRange(pkt, 12, 16);
        byte[] dstIp = Arrays.copyOfRange(pkt, 16, 20);
        if (!Arrays.equals(srcIp, peerIp)) {
            return;
        }
        byte[] payload = Arrays.copyOfRange(pkt, ihl, totalLen);
        rxPkts.incrementAndGet();

        long now = System.currentTimeMillis();
        if (proto == PROTO_ICMP) {
            handleIcmp(srcIp, dstIp, payload);
        } else if (proto == PROTO_UDP) {
            handleUdp(dstIp, payload, now);
        } else if (proto == PROTO_TCP) {
            handleTcp(srcIp, dstIp, payload, now);
        }
    }

    private void handleIcmp(byte[] srcIp, byte[] dstIp, byte[] payload) {
        if (payload.length < 8 || inetChecksum(payload, 0, payload.length) != 0) {
            return;
        }
        int type = payload[0] & 0xFF;
        int code = payload[1] & 0xFF;
        byte[] rest = Arrays.copyOfRange(payload, 4, 8);
        byte[] body = Arrays.copyOfRange(payload, 8, payload.length);
        if (type == 8 && code == 0) {
            sendIp(dstIp, srcIp, PROTO_ICMP, buildIcmp(0, 0, rest, body));
        } else if (type == 0 && code == 0) {
            int pid = getU16(rest, 0);
            int seq = getU16(rest, 2);
            Long t0;
            synchronized (pingSentMs) {
                t0 = pingSentMs.remove(seq);
            }
            if (pid == pingId && t0 != null) {
                long rtt = System.currentTimeMillis() - t0;
                emit("Ping reply from " + peerIpStr + " seq=" + seq + " time=" + rtt + " ms");
            }
        }
    }

    private void handleUdp(byte[] dstIp, byte[] payload, long now) {
        if (payload.length < 8) {
            return;
        }
        int sport = getU16(payload, 0);
        int dport = getU16(payload, 2);
        int ulen = getU16(payload, 4);
        if (ulen < 8 || ulen > payload.length) {
            return;
        }
        byte[] data = Arrays.copyOfRange(payload, 8, ulen);
        FlowKey key = new FlowKey(sport, dstIp, dport);
        UdpEntry entry = udpMap.get(key);
        if (entry == null) {
            try {
                DatagramChannel ch = DatagramChannel.open();
                ch.configureBlocking(false);
                SelectionKey sk = ch.register(selector, SelectionKey.OP_READ);
                entry = new UdpEntry(key, ch, sk, now);
                sk.attach(entry);
                udpMap.put(key, entry);
            } catch (IOException e) {
                return;
            }
        }
        entry.lastActiveMs = now;
        try {
            String target = (dport == 53 && dnsServer != null && !dnsServer.isEmpty())
                    ? dnsServer
                    : ipToString(dstIp);
            entry.channel.send(ByteBuffer.wrap(data), new InetSocketAddress(target, dport));
        } catch (IOException ignored) {
        }
    }

    private void readUdp(UdpEntry entry, ByteBuffer buf, long now) {
        buf.clear();
        try {
            if (entry.channel.receive(buf) == null) {
                return;
            }
            buf.flip();
            byte[] data = new byte[buf.remaining()];
            buf.get(data);
            entry.lastActiveMs = now;
            byte[] seg = buildUdp(entry.key.remoteIp, peerIp, entry.key.remotePort, entry.key.peerPort, data);
            sendIp(entry.key.remoteIp, peerIp, PROTO_UDP, seg);
        } catch (IOException e) {
            closeUdp(entry);
        }
    }

    private void closeUdp(UdpEntry entry) {
        udpMap.remove(entry.key);
        entry.selKey.cancel();
        try {
            entry.channel.close();
        } catch (IOException ignored) {
        }
    }

    private void handleTcp(byte[] srcIp, byte[] dstIp, byte[] payload, long now) {
        if (payload.length < 20) {
            return;
        }
        int sport = getU16(payload, 0);
        int dport = getU16(payload, 2);
        long seq = getU32(payload, 4);
        long ack = getU32(payload, 8);
        int dataOff = ((payload[12] & 0xFF) >> 4) * 4;
        int flags = payload[13] & 0xFF;
        int wnd = getU16(payload, 14);
        if (dataOff < 20 || dataOff > payload.length) {
            return;
        }
        if (transportChecksum(srcIp, dstIp, PROTO_TCP, payload) != 0) {
            return;
        }
        byte[] options = Arrays.copyOfRange(payload, 20, dataOff);
        byte[] data = Arrays.copyOfRange(payload, dataOff, payload.length);
        FlowKey key = new FlowKey(sport, dstIp, dport);
        TcpConn c = tcpMap.get(key);

        if ((flags & TCP_RST) != 0) {
            if (c != null) {
                closeTcp(c, false);
            }
            return;
        }

        if (c == null) {
            if ((flags & TCP_SYN) != 0 && (flags & TCP_ACK) == 0) {
                openOutboundTcp(key, seq, wnd, parseTcpMss(options), now);
            } else {
                long bump = data.length + ((flags & (TCP_SYN | TCP_FIN)) != 0 ? 1 : 0);
                sendTcpRst(dstIp, dport, sport, ack, (seq + bump) & 0xFFFFFFFFL, true);
            }
            return;
        }

        c.lastActiveMs = now;
        c.peerWnd = wnd;

        if (c.state == TcpState.CONNECTING_HOST) {
            return;
        }

        if (c.state == TcpState.SYN_SENT) {
            if ((flags & TCP_SYN) != 0 && (flags & TCP_ACK) != 0
                    && ack == ((c.sndUna + 1) & 0xFFFFFFFFL)) {
                c.peerMss = Math.min(TCP_MSS, Math.max(128, parseTcpMss(options)));
                c.sndUna = ack;
                c.synAcked = true;
                c.rcvNxt = (seq + 1) & 0xFFFFFFFFL;
                c.state = TcpState.ESTABLISHED;
                c.retxCount = 0;
                c.selKey.interestOps(SelectionKey.OP_READ);
                sendTcpSeg(c, TCP_ACK, c.sndNxt, null, null);
                emit("SSH/TCP connected -> " + peerIpStr + ":" + sport);
            }
            return;
        }

        if (c.state == TcpState.SYN_RCVD) {
            if ((flags & TCP_SYN) != 0) {
                sendTcpSeg(c, TCP_SYN | TCP_ACK, c.sndUna, null, mssOption(TCP_MSS));
                return;
            }
            if ((flags & TCP_ACK) != 0) {
                if (ack == ((c.sndUna + 1) & 0xFFFFFFFFL)) {
                    c.sndUna = ack;
                    c.synAcked = true;
                    c.state = TcpState.ESTABLISHED;
                    c.retxCount = 0;
                    c.selKey.interestOps(SelectionKey.OP_READ);
                } else {
                    return;
                }
            }
        }

        if (c.state != TcpState.ESTABLISHED) {
            return;
        }

        if ((flags & TCP_ACK) != 0) {
            long maxAck = c.localEndSeq();
            if (seqGt(ack, c.sndUna) && seqLe(ack, maxAck)) {
                long delta = (ack - c.sndUna) & 0xFFFFFFFFL;
                if (c.synSent && !c.synAcked && delta > 0) {
                    c.synAcked = true;
                    c.sndUna = (c.sndUna + 1) & 0xFFFFFFFFL;
                    delta--;
                }
                if (delta > 0 && c.txBuf.size() > 0) {
                    int drop = (int) Math.min(delta, c.txBuf.size());
                    c.txBuf.dropFront(drop);
                    c.sndUna = (c.sndUna + drop) & 0xFFFFFFFFL;
                    c.txSent = Math.max(0, c.txSent - drop);
                    delta -= drop;
                }
                if (delta > 0 && c.finSent && !c.finAcked) {
                    c.finAcked = true;
                    c.sndUna = (c.sndUna + 1) & 0xFFFFFFFFL;
                }
                c.retxCount = 0;
            }
        }

        boolean needAck = false;
        if (data.length > 0) {
            if (seq == c.rcvNxt) {
                try {
                    ByteBuffer bb = ByteBuffer.wrap(data);
                    int written = 0;
                    while (bb.hasRemaining()) {
                        int n = c.channel.write(bb);
                        if (n <= 0) {
                            break;
                        }
                        written += n;
                    }
                    c.rcvNxt = (c.rcvNxt + written) & 0xFFFFFFFFL;
                } catch (IOException e) {
                    closeTcp(c, true);
                    return;
                }
            }
            needAck = true;
        }

        if ((flags & TCP_FIN) != 0 && !c.peerFin) {
            long finSeq = (seq + data.length) & 0xFFFFFFFFL;
            if (finSeq == c.rcvNxt) {
                c.peerFin = true;
                c.rcvNxt = (c.rcvNxt + 1) & 0xFFFFFFFFL;
                needAck = true;
                try {
                    c.channel.shutdownOutput();
                } catch (IOException ignored) {
                }
            }
        }

        if (needAck) {
            sendTcpSeg(c, TCP_ACK, c.sndNxt, null, null);
        }

        pumpTcpTx(c);

        if (c.peerFin && c.finAcked) {
            closeTcp(c, false);
        }
    }

    private void openOutboundTcp(FlowKey key, long peerSeq, int peerWnd, int peerMss, long now) {
        String dstStr = ipToString(key.remoteIp);
        try {
            SocketChannel ch = SocketChannel.open();
            ch.configureBlocking(false);
            InetSocketAddress to = new InetSocketAddress(dstStr, key.remotePort);
            if (key.remotePort == HttpsRelay.PORT && dstStr.equals(HttpsRelay.IP)) {
                if (httpsRelay == null) {
                    httpsRelay = new HttpsRelay();
                }
                to = httpsRelay.address();
            }
            boolean immediate = ch.connect(to);
            SelectionKey sk = ch.register(selector, immediate ? 0 : SelectionKey.OP_CONNECT);
            long isn = rng.nextInt(0x7FFFFFFF);
            TcpConn c = new TcpConn(
                    key, ch, sk, TcpState.CONNECTING_HOST,
                    isn, isn, (peerSeq + 1) & 0xFFFFFFFFL,
                    peerWnd, Math.min(TCP_MSS, Math.max(128, peerMss)), now);
            sk.attach(c);
            tcpMap.put(key, c);
            if (immediate) {
                finishOutboundConnect(c);
            }
        } catch (IOException e) {
            sendTcpRst(key.remoteIp, key.remotePort, key.peerPort, 0, (peerSeq + 1) & 0xFFFFFFFFL, true);
        }
    }

    private void finishOutboundConnect(TcpConn c) {
        try {
            if (!c.channel.finishConnect()) {
                return;
            }
        } catch (IOException e) {
            closeTcp(c, true);
            return;
        }
        c.state = TcpState.SYN_RCVD;
        c.synSent = true;
        c.sndNxt = (c.sndUna + 1) & 0xFFFFFFFFL;
        c.retxCount = 0;
        c.selKey.interestOps(0);
        sendTcpSeg(c, TCP_SYN | TCP_ACK, c.sndUna, null, mssOption(TCP_MSS));
    }

    private int allocEphemPort() throws IOException {
        for (int i = 0; i < 10000; i++) {
            int p = nextEphemPort++;
            if (nextEphemPort > 60000) {
                nextEphemPort = 40000;
            }
            if (!tcpMap.containsKey(new FlowKey(22, localIp, p))) {
                return p;
            }
        }
        throw new IOException("No ephemeral ports left");
    }

    private void acceptSshClient(long now) {
        SocketChannel cs = null;
        try {
            cs = sshServer.accept();
            if (cs == null) {
                return;
            }
            cs.configureBlocking(false);
            int eport = allocEphemPort();
            SelectionKey sk = cs.register(selector, 0);
            long isn = rng.nextInt(0x7FFFFFFF);
            FlowKey key = new FlowKey(22, localIp, eport);
            TcpConn c = new TcpConn(
                    key, cs, sk, TcpState.SYN_SENT,
                    isn, (isn + 1) & 0xFFFFFFFFL, 0, 1024, TCP_MSS, now);
            c.synSent = true;
            sk.attach(c);
            tcpMap.put(key, c);
            sendTcpSeg(c, TCP_SYN, c.sndUna, null, mssOption(TCP_MSS));
            emit("SSH client accepted (eport " + eport + ")");
        } catch (IOException e) {
            if (cs != null) {
                try {
                    cs.close();
                } catch (IOException ignored) {
                }
            }
        }
    }

    private void readHostTcp(TcpConn c, ByteBuffer buf, long now) {
        if (c.state != TcpState.ESTABLISHED || c.hostEof || c.txBuf.size() >= 8192) {
            return;
        }
        buf.clear();
        try {
            int n = c.channel.read(buf);
            if (n < 0) {
                c.hostEof = true;
                c.finQueued = true;
                c.selKey.interestOps(0);
            } else if (n > 0) {
                buf.flip();
                byte[] data = new byte[n];
                buf.get(data);
                c.txBuf.append(data);
                c.lastActiveMs = now;
            }
        } catch (IOException e) {
            c.hostEof = true;
            c.finQueued = true;
            c.selKey.interestOps(0);
        }
        pumpTcpTx(c);
    }

    private void pumpTcpTx(TcpConn c) {
        if (c.state != TcpState.ESTABLISHED) {
            return;
        }
        int maxInflight = Math.min(TCP_MAX_INFLIGHT, Math.max(c.peerMss, c.peerWnd));
        while (c.txSent < c.txBuf.size() && c.txSent < maxInflight) {
            int avail = Math.min(c.peerMss, Math.min(c.txBuf.size() - c.txSent, maxInflight - c.txSent));
            if (avail <= 0) {
                break;
            }
            byte[] chunk = c.txBuf.slice(c.txSent, avail);
            long seq = (c.sndUna + c.txSent) & 0xFFFFFFFFL;
            int flags = TCP_ACK | (c.txSent + avail == c.txBuf.size() ? TCP_PSH : 0);
            sendTcpSeg(c, flags, seq, chunk, null);
            c.txSent += avail;
            c.sndNxt = (c.sndUna + c.txSent) & 0xFFFFFFFFL;
        }
        if (c.finQueued && !c.finSent && c.txSent == c.txBuf.size()) {
            long finSeq = (c.sndUna + c.txBuf.size()) & 0xFFFFFFFFL;
            sendTcpSeg(c, TCP_FIN | TCP_ACK, finSeq, null, null);
            c.finSent = true;
            c.sndNxt = (finSeq + 1) & 0xFFFFFFFFL;
        }
    }

    private void checkTimers(long now) {
        for (UdpEntry u : new ArrayList<>(udpMap.values())) {
            if (now - u.lastActiveMs > UDP_IDLE_MS) {
                closeUdp(u);
            }
        }
        for (TcpConn c : new ArrayList<>(tcpMap.values())) {
            if (c.state == TcpState.CONNECTING_HOST) {
                if (now - c.lastActiveMs > TCP_CONNECT_MS) {
                    closeTcp(c, true);
                }
            } else if (c.state == TcpState.SYN_SENT || c.state == TcpState.SYN_RCVD) {
                if (now - c.lastTxMs >= TCP_RETX_MS) {
                    if (c.retxCount >= 5) {
                        closeTcp(c, c.state == TcpState.SYN_RCVD);
                        continue;
                    }
                    c.retxCount++;
                    int flags = c.state == TcpState.SYN_SENT ? TCP_SYN : (TCP_SYN | TCP_ACK);
                    sendTcpSeg(c, flags, c.sndUna, null, mssOption(TCP_MSS));
                }
            } else if (c.state == TcpState.ESTABLISHED) {
                if (c.txSent > 0 || (c.finSent && !c.finAcked)) {
                    if (now - c.lastTxMs >= TCP_RETX_MS) {
                        if (c.retxCount >= TCP_MAX_RETX) {
                            closeTcp(c, true);
                            continue;
                        }
                        c.retxCount++;
                        if (c.txSent > 0) {
                            byte[] chunk = c.txBuf.slice(0, Math.min(c.peerMss, c.txSent));
                            sendTcpSeg(c, TCP_ACK | TCP_PSH, c.sndUna, chunk, null);
                        } else if (c.finSent && !c.finAcked) {
                            sendTcpSeg(c, TCP_FIN | TCP_ACK, c.sndUna, null, null);
                        }
                    }
                } else if (now - c.lastActiveMs > TCP_IDLE_MS) {
                    closeTcp(c, true);
                }
            }
        }
    }

    private void closeTcp(TcpConn c, boolean sendRst) {
        if (c.state == TcpState.CLOSED) {
            return;
        }
        if (sendRst) {
            sendTcpRst(c.key.remoteIp, c.key.remotePort, c.key.peerPort, c.sndNxt, c.rcvNxt, true);
        }
        c.state = TcpState.CLOSED;
        tcpMap.remove(c.key);
        c.selKey.cancel();
        try {
            c.channel.close();
        } catch (IOException ignored) {
        }
    }

    /* Packet helpers (package-private so host unit tests can reuse them). */

    static byte[] slipEncode(byte[] pkt) {
        ByteArrayOutputStream bo = new ByteArrayOutputStream(pkt.length + 16);
        bo.write(SLIP_END);
        for (byte raw : pkt) {
            int b = raw & 0xFF;
            if (b == SLIP_END) {
                bo.write(SLIP_ESC);
                bo.write(SLIP_ESC_END);
            } else if (b == SLIP_ESC) {
                bo.write(SLIP_ESC);
                bo.write(SLIP_ESC_ESC);
            } else {
                bo.write(b);
            }
        }
        bo.write(SLIP_END);
        return bo.toByteArray();
    }

    static class SlipDecoder {
        private final ByteArrayOutputStream buf = new ByteArrayOutputStream();
        private final int maxLen;
        private boolean esc = false;

        SlipDecoder(int maxLen) {
            this.maxLen = maxLen;
        }

        List<byte[]> feed(byte[] data, int len) {
            List<byte[]> out = new ArrayList<>();
            for (int i = 0; i < len; i++) {
                int b = data[i] & 0xFF;
                if (b == SLIP_END) {
                    if (buf.size() > 0) {
                        out.add(buf.toByteArray());
                        buf.reset();
                    }
                    esc = false;
                } else if (esc) {
                    if (b == SLIP_ESC_END) {
                        buf.write(SLIP_END);
                    } else if (b == SLIP_ESC_ESC) {
                        buf.write(SLIP_ESC);
                    } else {
                        buf.write(b);
                    }
                    esc = false;
                } else if (b == SLIP_ESC) {
                    esc = true;
                } else if (buf.size() < maxLen) {
                    buf.write(b);
                }
            }
            return out;
        }
    }

    static int inetChecksum(byte[] data, int off, int len) {
        long sum = 0;
        int end = off + len;
        int i = off;
        while (i + 1 < end) {
            sum += ((data[i] & 0xFF) << 8) | (data[i + 1] & 0xFF);
            i += 2;
        }
        if (i < end) {
            sum += (data[i] & 0xFF) << 8;
        }
        while ((sum >> 16) != 0) {
            sum = (sum & 0xFFFF) + (sum >> 16);
        }
        return (int) ((~sum) & 0xFFFF);
    }

    static int transportChecksum(byte[] srcIp, byte[] dstIp, int proto, byte[] seg) {
        byte[] pseudo = new byte[12 + seg.length];
        System.arraycopy(srcIp, 0, pseudo, 0, 4);
        System.arraycopy(dstIp, 0, pseudo, 4, 4);
        pseudo[8] = 0;
        pseudo[9] = (byte) proto;
        putU16(pseudo, 10, seg.length);
        System.arraycopy(seg, 0, pseudo, 12, seg.length);
        return inetChecksum(pseudo, 0, pseudo.length);
    }

    static byte[] buildIpv4(byte[] srcIp, byte[] dstIp, int proto, byte[] payload, int id) {
        byte[] pkt = new byte[20 + payload.length];
        pkt[0] = 0x45;
        putU16(pkt, 2, pkt.length);
        putU16(pkt, 4, id);
        pkt[8] = 64;
        pkt[9] = (byte) proto;
        System.arraycopy(srcIp, 0, pkt, 12, 4);
        System.arraycopy(dstIp, 0, pkt, 16, 4);
        putU16(pkt, 10, inetChecksum(pkt, 0, 20));
        System.arraycopy(payload, 0, pkt, 20, payload.length);
        return pkt;
    }

    static byte[] buildIcmp(int type, int code, byte[] rest, byte[] body) {
        byte[] pkt = new byte[8 + body.length];
        pkt[0] = (byte) type;
        pkt[1] = (byte) code;
        System.arraycopy(rest, 0, pkt, 4, 4);
        System.arraycopy(body, 0, pkt, 8, body.length);
        putU16(pkt, 2, inetChecksum(pkt, 0, pkt.length));
        return pkt;
    }

    static byte[] buildUdp(byte[] srcIp, byte[] dstIp, int sport, int dport, byte[] payload) {
        byte[] seg = new byte[8 + payload.length];
        putU16(seg, 0, sport);
        putU16(seg, 2, dport);
        putU16(seg, 4, seg.length);
        System.arraycopy(payload, 0, seg, 8, payload.length);
        int cs = transportChecksum(srcIp, dstIp, PROTO_UDP, seg);
        if (cs == 0) {
            cs = 0xFFFF;
        }
        putU16(seg, 6, cs);
        return seg;
    }

    static byte[] buildTcp(
            byte[] srcIp, byte[] dstIp, int sport, int dport,
            long seq, long ack, int flags, int wnd, byte[] payload, byte[] options) {
        int optLen = options == null ? 0 : options.length;
        int pad = (4 - (optLen % 4)) % 4;
        int hdrLen = 20 + optLen + pad;
        int payLen = payload == null ? 0 : payload.length;
        byte[] seg = new byte[hdrLen + payLen];
        putU16(seg, 0, sport);
        putU16(seg, 2, dport);
        putU32(seg, 4, seq);
        putU32(seg, 8, ack);
        seg[12] = (byte) ((hdrLen / 4) << 4);
        seg[13] = (byte) flags;
        putU16(seg, 14, Math.max(0, Math.min(65535, wnd)));
        if (options != null && optLen > 0) {
            System.arraycopy(options, 0, seg, 20, optLen);
        }
        if (payload != null && payLen > 0) {
            System.arraycopy(payload, 0, seg, hdrLen, payLen);
        }
        putU16(seg, 16, transportChecksum(srcIp, dstIp, PROTO_TCP, seg));
        return seg;
    }

    static int parseTcpMss(byte[] options) {
        int i = 0;
        while (i < options.length) {
            int kind = options[i] & 0xFF;
            if (kind == 0) {
                break;
            }
            if (kind == 1) {
                i++;
                continue;
            }
            if (i + 1 >= options.length) {
                break;
            }
            int len = options[i + 1] & 0xFF;
            if (len < 2 || i + len > options.length) {
                break;
            }
            if (kind == 2 && len == 4) {
                return getU16(options, i + 2);
            }
            i += len;
        }
        return 536;
    }

    static int getU16(byte[] b, int off) {
        return ((b[off] & 0xFF) << 8) | (b[off + 1] & 0xFF);
    }

    static long getU32(byte[] b, int off) {
        return ((b[off] & 0xFFL) << 24)
                | ((b[off + 1] & 0xFFL) << 16)
                | ((b[off + 2] & 0xFFL) << 8)
                | (b[off + 3] & 0xFFL);
    }

    static void putU16(byte[] b, int off, int v) {
        b[off] = (byte) ((v >> 8) & 0xFF);
        b[off + 1] = (byte) (v & 0xFF);
    }

    static void putU32(byte[] b, int off, long v) {
        b[off] = (byte) ((v >> 24) & 0xFF);
        b[off + 1] = (byte) ((v >> 16) & 0xFF);
        b[off + 2] = (byte) ((v >> 8) & 0xFF);
        b[off + 3] = (byte) (v & 0xFF);
    }

    static boolean seqLt(long a, long b) {
        return ((a - b) & 0xFFFFFFFFL) >= 0x80000000L;
    }

    static boolean seqLe(long a, long b) {
        return a == b || seqLt(a, b);
    }

    static boolean seqGt(long a, long b) {
        return seqLt(b, a);
    }

    static String ipToString(byte[] raw) {
        return (raw[0] & 0xFF) + "." + (raw[1] & 0xFF) + "."
                + (raw[2] & 0xFF) + "." + (raw[3] & 0xFF);
    }

    private enum TcpState {
        CONNECTING_HOST, SYN_SENT, SYN_RCVD, ESTABLISHED, CLOSED
    }

    private static final class FlowKey {
        final int peerPort;
        final byte[] remoteIp;
        final int remotePort;

        FlowKey(int peerPort, byte[] remoteIp, int remotePort) {
            this.peerPort = peerPort;
            this.remoteIp = remoteIp;
            this.remotePort = remotePort;
        }

        @Override
        public boolean equals(Object o) {
            if (!(o instanceof FlowKey)) {
                return false;
            }
            FlowKey other = (FlowKey) o;
            return peerPort == other.peerPort
                    && remotePort == other.remotePort
                    && Arrays.equals(remoteIp, other.remoteIp);
        }

        @Override
        public int hashCode() {
            int h = peerPort * 31 + remotePort;
            return h * 31 + Arrays.hashCode(remoteIp);
        }
    }

    private static final class UdpEntry {
        final FlowKey key;
        final DatagramChannel channel;
        final SelectionKey selKey;
        long lastActiveMs;

        UdpEntry(FlowKey key, DatagramChannel channel, SelectionKey selKey, long now) {
            this.key = key;
            this.channel = channel;
            this.selKey = selKey;
            this.lastActiveMs = now;
        }
    }

    private static final class ByteQueue {
        private byte[] buf = new byte[1024];
        private int head = 0;
        private int tail = 0;

        int size() {
            return tail - head;
        }

        void append(byte[] data) {
            int need = tail - head + data.length;
            if (tail + data.length > buf.length) {
                int newCap = Math.max(buf.length, 1024);
                while (newCap < need) {
                    newCap *= 2;
                }
                byte[] nbuf = new byte[newCap];
                System.arraycopy(buf, head, nbuf, 0, tail - head);
                tail -= head;
                head = 0;
                buf = nbuf;
            }
            System.arraycopy(data, 0, buf, tail, data.length);
            tail += data.length;
        }

        void dropFront(int n) {
            head += n;
            if (head == tail) {
                head = 0;
                tail = 0;
            }
        }

        byte[] slice(int off, int len) {
            return Arrays.copyOfRange(buf, head + off, head + off + len);
        }
    }

    private static final class TcpConn {
        final FlowKey key;
        final SocketChannel channel;
        final SelectionKey selKey;
        TcpState state;
        long sndUna;
        long sndNxt;
        long rcvNxt;
        int peerWnd;
        int peerMss;
        final ByteQueue txBuf = new ByteQueue();
        int txSent = 0;
        boolean synSent = false;
        boolean synAcked = false;
        boolean finQueued = false;
        boolean finSent = false;
        boolean finAcked = false;
        boolean peerFin = false;
        boolean hostEof = false;
        long lastTxMs;
        long lastActiveMs;
        int retxCount = 0;

        TcpConn(
                FlowKey key, SocketChannel channel, SelectionKey selKey, TcpState state,
                long sndUna, long sndNxt, long rcvNxt, int peerWnd, int peerMss, long now) {
            this.key = key;
            this.channel = channel;
            this.selKey = selKey;
            this.state = state;
            this.sndUna = sndUna;
            this.sndNxt = sndNxt;
            this.rcvNxt = rcvNxt;
            this.peerWnd = peerWnd;
            this.peerMss = peerMss;
            this.lastTxMs = now;
            this.lastActiveMs = now;
        }

        long localEndSeq() {
            long s = sndUna;
            if (synSent && !synAcked) {
                s++;
            }
            s += txBuf.size();
            if (finSent && !finAcked) {
                s++;
            }
            return s & 0xFFFFFFFFL;
        }
    }
}
