#!/usr/bin/env python3
"""btslip_proxy.py - Userspace SLIP router/NAT + SSH port-forward over BT SPP.

Bridges a Garmin nuvi running NuttX SLIP (1390: sl0 over /dev/btspp; or the
USB cable, --usb) to the host network without slattach, iptables, or sudo:
  - Replies to ICMP echo requests (ping 10.0.0.1) and optionally sends --ping
  - NATs outbound UDP (DNS, NTP, etc.) through host SOCK_DGRAM sockets
  - Proxies outbound TCP (HTTP wget, APIs, etc.) through host SOCK_STREAM sockets
  - Forwards an inbound TCP listener (default 127.0.0.1:2222) to 10.0.0.2:22 (SSH)
  - Provides --mkpasswd USER PASSWORD to generate NuttX fsutils/passwd lines

This also serves as the protocol blueprint for an unrooted Android companion app
(BluetoothSocket + ServerSocket + Socket/DatagramSocket).
"""

import argparse
import base64
import errno
import hashlib
import http.client
import http.server
import ipaddress
import os
import secrets
import select
import signal
import socket
import struct
import sys
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

SLIP_END = 0xC0
SLIP_ESC = 0xDB
SLIP_ESC_END = 0xDC
SLIP_ESC_ESC = 0xDD

PROTO_ICMP = 1
PROTO_TCP = 6
PROTO_UDP = 17

TCP_FIN = 0x01
TCP_SYN = 0x02
TCP_RST = 0x04
TCP_PSH = 0x08
TCP_ACK = 0x10

TCP_MSS = 512           # Fits comfortably in NuttX CONFIG_NET_SLIP_PKTSIZE=576
TCP_RECV_WND = 3072     # Fits inside 1390's 4096-byte g_spp_rx ring buffer
TCP_MAX_INFLIGHT = 2048 # Cap unacked bytes to avoid overflowing 1390 RX ring
TCP_RETX_SEC = 1.5
TCP_MAX_RETX = 10
TCP_IDLE_SEC = 300.0
TCP_CONNECT_SEC = 15.0
UDP_IDLE_SEC = 30.0
SLIP_WRITE_CHUNK = 96   # Matches 1390 SPP_TX_MAX for gentle pacing
SLIP_CHUNK_DELAY = 0.008


def b64url_unpadded(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).decode("ascii").rstrip("=")


def mkpasswd_line(user: str, password: str, iterations: int = 10000) -> str:
    """Format a NuttX apps/fsutils/passwd PBKDF2-HMAC-SHA256 entry."""
    specials = "!@#$%^&*()_+-=[]{}|;:,.<>?"
    if (
        len(password) < 8
        or not any(c.isupper() for c in password)
        or not any(c.islower() for c in password)
        or not any(c.isdigit() for c in password)
        or not any(c in specials for c in password)
    ):
        raise ValueError(
            "password must be >=8 chars with upper, lower, digit, and special"
        )
    salt = secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac(
        "sha256", password.encode("utf-8"), salt, iterations, dklen=32
    )
    return (
        f"{user}:$pbkdf2-sha256${iterations}$"
        f"{b64url_unpadded(salt)}${b64url_unpadded(digest)}:0:0:/"
    )


def inet_checksum(data: bytes) -> int:
    if len(data) & 1:
        data = data + b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) | data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def transport_checksum(src_ip: bytes, dst_ip: bytes, proto: int, seg: bytes) -> int:
    pseudo = src_ip + dst_ip + struct.pack("!BBH", 0, proto, len(seg))
    return inet_checksum(pseudo + seg)


def ip_to_bytes(ip: str) -> bytes:
    return socket.inet_aton(ip)


def bytes_to_ip(raw: bytes) -> str:
    return socket.inet_ntoa(raw)


def slip_encode(pkt: bytes) -> bytes:
    out = bytearray()
    out.append(SLIP_END)
    for b in pkt:
        if b == SLIP_END:
            out.append(SLIP_ESC)
            out.append(SLIP_ESC_END)
        elif b == SLIP_ESC:
            out.append(SLIP_ESC)
            out.append(SLIP_ESC_ESC)
        else:
            out.append(b)
    out.append(SLIP_END)
    return bytes(out)


class SlipDecoder:
    def __init__(self, max_len: int = 2048):
        self.buf = bytearray()
        self.esc = False
        self.max_len = max_len

    def feed(self, data: bytes) -> List[bytes]:
        packets: List[bytes] = []
        for b in data:
            if b == SLIP_END:
                if self.buf:
                    packets.append(bytes(self.buf))
                    self.buf.clear()
                self.esc = False
            elif self.esc:
                if b == SLIP_ESC_END:
                    self.buf.append(SLIP_END)
                elif b == SLIP_ESC_ESC:
                    self.buf.append(SLIP_ESC)
                else:
                    self.buf.append(b)
                self.esc = False
            elif b == SLIP_ESC:
                self.esc = True
            else:
                if len(self.buf) < self.max_len:
                    self.buf.append(b)
        return packets


def build_ipv4(src_ip: bytes, dst_ip: bytes, proto: int, payload: bytes, ip_id: int) -> bytes:
    total_len = 20 + len(payload)
    hdr = struct.pack(
        "!BBHHHBBH4s4s",
        0x45,
        0,
        total_len,
        ip_id & 0xFFFF,
        0,
        64,
        proto,
        0,
        src_ip,
        dst_ip,
    )
    csum = inet_checksum(hdr)
    hdr = hdr[:10] + struct.pack("!H", csum) + hdr[12:]
    return hdr + payload


def build_tcp(
    src_ip: bytes,
    dst_ip: bytes,
    sport: int,
    dport: int,
    seq: int,
    ack: int,
    flags: int,
    window: int,
    payload: bytes = b"",
    options: bytes = b"",
) -> bytes:
    if len(options) % 4:
        options = options + b"\x00" * (4 - (len(options) % 4))
    data_off = (5 + len(options) // 4) << 4
    hdr = struct.pack(
        "!HHLLBBHHH",
        sport,
        dport,
        seq & 0xFFFFFFFF,
        ack & 0xFFFFFFFF,
        data_off,
        flags,
        max(0, min(65535, window)),
        0,
        0,
    )
    seg = hdr + options + payload
    csum = transport_checksum(src_ip, dst_ip, PROTO_TCP, seg)
    return seg[:16] + struct.pack("!H", csum) + seg[18:]


def build_udp(
    src_ip: bytes, dst_ip: bytes, sport: int, dport: int, payload: bytes
) -> bytes:
    length = 8 + len(payload)
    hdr = struct.pack("!HHHH", sport, dport, length, 0)
    seg = hdr + payload
    csum = transport_checksum(src_ip, dst_ip, PROTO_UDP, seg)
    if csum == 0:
        csum = 0xFFFF
    return seg[:6] + struct.pack("!H", csum) + seg[8:]


def build_icmp(icmp_type: int, code: int, rest: bytes, payload: bytes) -> bytes:
    hdr = struct.pack("!BBH4s", icmp_type, code, 0, rest)
    pkt = hdr + payload
    csum = inet_checksum(pkt)
    return pkt[:2] + struct.pack("!H", csum) + pkt[4:]


def parse_tcp_mss(options: bytes) -> int:
    i = 0
    while i < len(options):
        kind = options[i]
        if kind == 0:
            break
        if kind == 1:
            i += 1
            continue
        if i + 1 >= len(options):
            break
        opt_len = options[i + 1]
        if opt_len < 2 or i + opt_len > len(options):
            break
        if kind == 2 and opt_len == 4:
            return struct.unpack("!H", options[i + 2 : i + 4])[0]
        i += opt_len
    return 536


def seq_lt(a: int, b: int) -> bool:
    return ((a - b) & 0xFFFFFFFF) >= 0x80000000


def seq_le(a: int, b: int) -> bool:
    return a == b or seq_lt(a, b)


def seq_gt(a: int, b: int) -> bool:
    return seq_lt(b, a)


# The unit has no TLS.  Like the ESP32 bridge, answer
# http://10.0.1.1/get?https://... with the body of that page.

RELAY_ADDR = ("10.0.1.1", 80)
RELAY_MAX = 4 << 20
_relay = None


class RelayHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self) -> None:
        if not self.path.startswith("/get?https://"):
            self.send_error(404)
            return
        try:
            req = urllib.request.Request(self.path[5:], headers={"User-Agent": "nuvi-bridge"})
            with urllib.request.urlopen(req, timeout=10) as r:
                status, body = r.status, r.read(RELAY_MAX)
        except urllib.error.HTTPError as e:
            status, body = e.code, b""
        except (OSError, ValueError, http.client.HTTPException):
            status, body = 502, b""
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args) -> None:
        pass


def relay_address() -> Tuple[str, int]:
    global _relay
    if _relay is None:
        _relay = http.server.ThreadingHTTPServer(("127.0.0.1", 0), RelayHandler)
        _relay.daemon_threads = True
        threading.Thread(target=_relay.serve_forever, daemon=True).start()
    return _relay.server_address


class StreamLink:
    """Thin wrapper around a non-blocking RFCOMM socket or serial port."""

    def __init__(self, bt_addr: Optional[str], channel: int, serial_path: Optional[str], baud: int):
        self.sock: Optional[socket.socket] = None
        self.ser = None
        self.tx_buf = bytearray()
        self.last_tx = 0.0
        if bt_addr:
            s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
            s.settimeout(15.0)
            s.connect((bt_addr, channel))
            s.setblocking(False)
            self.sock = s
        elif serial_path:
            import serial  # type: ignore

            self.ser = serial.Serial(serial_path, baudrate=baud, timeout=0, write_timeout=0)
        else:
            raise ValueError("either --bt-addr or --serial is required")

    def fileno(self) -> Optional[int]:
        if self.sock is not None:
            return self.sock.fileno()
        if self.ser is not None:
            try:
                return self.ser.fileno()
            except Exception:
                return None
        return None

    def read(self) -> bytes:
        if self.sock is not None:
            try:
                data = self.sock.recv(4096)
                if not data:
                    raise ConnectionError("RFCOMM link closed by peer")
                return data
            except BlockingIOError:
                return b""
        data = self.ser.read(4096)
        return data or b""

    def enqueue(self, data: bytes) -> None:
        self.tx_buf.extend(data)

    def has_pending(self) -> bool:
        return len(self.tx_buf) > 0

    def flush(self, now: float) -> float:
        """Write up to SLIP_WRITE_CHUNK bytes respecting gentle pacing.
        Returns seconds until next write attempt is allowed (0 if idle)."""
        if not self.tx_buf:
            return 0.0
        wait = (self.last_tx + SLIP_CHUNK_DELAY) - now
        if wait > 0:
            return wait
        chunk = bytes(self.tx_buf[:SLIP_WRITE_CHUNK])
        try:
            if self.sock is not None:
                sent = self.sock.send(chunk)
            else:
                sent = self.ser.write(chunk) or 0
        except BlockingIOError:
            return SLIP_CHUNK_DELAY
        if sent > 0:
            del self.tx_buf[:sent]
            self.last_tx = now
            return SLIP_CHUNK_DELAY if self.tx_buf else 0.0
        return SLIP_CHUNK_DELAY

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        if self.ser is not None:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None


class UsbLink:
    """The network link beside the USB console (docs/networking.md), as the
    ESP32 bridge does it.  Console text goes to stdout; console() sends input."""

    ALIVE_SEC = 1.0      # nothing is sent unless the nuvi announced itself
    BEAT_SEC = 0.5       # an empty packet keeps the link up when idle

    def __init__(self, pid: int, echo: bool = True):
        import usb.core  # type: ignore
        import usb.util  # type: ignore

        self.usb = usb
        self.dev = usb.core.find(idVendor=0x1209, idProduct=pid)
        if self.dev is None:
            raise ConnectionError(f"no nuvi 1209:{pid:04x} on USB")
        usb.util.claim_interface(self.dev, 0)
        self.echo = echo
        self.text = ""
        self.tx_buf = bytearray()
        self.seen = 0.0
        self.last_tx = 0.0

    def fileno(self) -> Optional[int]:
        return None

    def read(self) -> bytes:
        out = bytearray()
        for _ in range(32):
            try:
                p = bytes(self.dev.read(0x81, 64, timeout=2))
            except self.usb.core.USBTimeoutError:
                break
            if len(p) >= 4 and p[0] == 0x6E and p[1] == len(p) - 4:      # 'n'
                self.seen = time.monotonic()
                out += p[4:]
            elif p[:1] == b"o":
                t = p[4:].decode("latin-1")
                self.text += t
                if self.echo:
                    print(t, end="", flush=True)
        return bytes(out)

    def enqueue(self, data: bytes) -> None:
        self.tx_buf.extend(data)

    def has_pending(self) -> bool:
        return len(self.tx_buf) > 0

    def flush(self, now: float) -> float:
        if now - self.seen > self.ALIVE_SEC:
            self.tx_buf.clear()
            return 0.0
        for _ in range(16):
            if not self.tx_buf and now - self.last_tx < self.BEAT_SEC:
                break
            chunk = bytes(self.tx_buf[:60])
            try:
                self.dev.write(1, bytes((0xF5, len(chunk), 1, 0x5A)) + chunk, timeout=1000)
            except self.usb.core.USBTimeoutError:
                return 0.01
            del self.tx_buf[:len(chunk)]
            self.last_tx = now
        return 0.001 if self.tx_buf else 0.0

    def console(self, line: str) -> None:
        """At most 3 bytes a packet: the USB loader ignores those."""
        b = line.encode() + b"\n"
        for i in range(0, len(b), 3):
            self.dev.write(1, b[i:i + 3], timeout=1000)

    def close(self) -> None:
        self.usb.util.dispose_resources(self.dev)


@dataclass
class UdpEntry:
    key: Tuple[int, bytes, int]  # (peer_sport, dst_ip, dst_dport)
    sock: socket.socket
    last_active: float


@dataclass
class TcpConn:
    # Tuple identifying the peer-side flow: (peer_port, remote_ip, remote_port)
    key: Tuple[int, bytes, int]
    direction: str  # "out" (1390 -> internet) or "in" (host listener -> 1390:22)
    sock: socket.socket
    state: str      # "CONNECTING_HOST", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "CLOSED"
    snd_una: int
    snd_nxt: int
    rcv_nxt: int
    peer_wnd: int = 1024
    peer_mss: int = TCP_MSS
    tx_buf: bytearray = field(default_factory=bytearray)
    tx_sent: int = 0
    syn_sent: bool = False
    syn_acked: bool = False
    fin_queued: bool = False
    fin_sent: bool = False
    fin_acked: bool = False
    peer_fin: bool = False
    host_eof: bool = False
    last_tx: float = 0.0
    last_active: float = 0.0
    retx_count: int = 0

    def local_end_seq(self) -> int:
        seq = self.snd_una
        if self.syn_sent and not self.syn_acked:
            seq += 1
        seq += len(self.tx_buf)
        if self.fin_sent and not self.fin_acked:
            seq += 1
        return seq & 0xFFFFFFFF


def detect_system_dns() -> Optional[str]:
    try:
        with open("/etc/resolv.conf", "r", encoding="utf-8") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2 and parts[0] == "nameserver":
                    ip = parts[1]
                    ipaddress.IPv4Address(ip)
                    return ip
    except Exception:
        pass
    return None


class SlipProxy:
    def __init__(
        self,
        link: StreamLink,
        local_ip: str,
        peer_ip: str,
        ssh_listen: Optional[Tuple[str, int]],
        do_ping: bool,
        verbose: bool,
        dns_server: Optional[str] = None,
    ):
        self.link = link
        self.local_ip_str = local_ip
        self.peer_ip_str = peer_ip
        self.local_ip = ip_to_bytes(local_ip)
        self.peer_ip = ip_to_bytes(peer_ip)
        self.dns_server = dns_server
        self.verbose = verbose
        self.decoder = SlipDecoder()
        self.ip_id = 1
        self.running = True
        self.do_ping = do_ping
        self.ping_id = os.getpid() & 0xFFFF
        self.ping_seq = 0
        self.ping_sent_at: Dict[int, float] = {}
        self.next_ephem_port = 40000

        self.udp_map: Dict[Tuple[int, bytes, int], UdpEntry] = {}
        self.udp_by_fd: Dict[int, UdpEntry] = {}
        self.tcp_map: Dict[Tuple[int, bytes, int], TcpConn] = {}
        self.tcp_by_fd: Dict[int, TcpConn] = {}

        self.ssh_server: Optional[socket.socket] = None
        if ssh_listen is not None:
            host, port = ssh_listen
            srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            srv.bind((host, port))
            srv.listen(4)
            srv.setblocking(False)
            self.ssh_server = srv
            print(f"[proxy] SSH forward listening on {host}:{port} -> {peer_ip}:22", flush=True)

        self.stats = {"rx_pkts": 0, "tx_pkts": 0, "icmp": 0, "udp": 0, "tcp": 0}

    def log(self, msg: str) -> None:
        if self.verbose:
            print(f"[proxy] {msg}", flush=True)

    def send_ip(self, src_ip: bytes, dst_ip: bytes, proto: int, payload: bytes) -> None:
        self.ip_id = (self.ip_id + 1) & 0xFFFF
        pkt = build_ipv4(src_ip, dst_ip, proto, payload, self.ip_id)
        self.link.enqueue(slip_encode(pkt))
        self.stats["tx_pkts"] += 1

    def send_icmp_ping(self) -> None:
        self.ping_seq = (self.ping_seq + 1) & 0xFFFF
        now = time.monotonic()
        self.ping_sent_at[self.ping_seq] = now
        rest = struct.pack("!HH", self.ping_id, self.ping_seq)
        payload = struct.pack("!d", now) + b"nuvi1390-btslip"
        self.send_ip(self.local_ip, self.peer_ip, PROTO_ICMP, build_icmp(8, 0, rest, payload))
        self.log(f"ICMP echo req seq={self.ping_seq} -> {self.peer_ip_str}")

    def send_tcp_rst(self, src_ip: bytes, sport: int, dport: int, seq: int, ack: int, with_ack: bool) -> None:
        flags = TCP_RST | (TCP_ACK if with_ack else 0)
        seg = build_tcp(src_ip, self.peer_ip, sport, dport, seq, ack if with_ack else 0, flags, 0)
        self.send_ip(src_ip, self.peer_ip, PROTO_TCP, seg)

    def send_tcp_seg(
        self,
        conn: TcpConn,
        flags: int,
        seq: int,
        payload: bytes = b"",
        options: bytes = b"",
    ) -> None:
        peer_port, remote_ip, remote_port = conn.key
        seg = build_tcp(
            remote_ip,
            self.peer_ip,
            remote_port,
            peer_port,
            seq,
            conn.rcv_nxt,
            flags,
            TCP_RECV_WND,
            payload=payload,
            options=options,
        )
        self.send_ip(remote_ip, self.peer_ip, PROTO_TCP, seg)
        conn.last_tx = time.monotonic()

    def alloc_ephem_port(self) -> int:
        for _ in range(10000):
            p = self.next_ephem_port
            self.next_ephem_port += 1
            if self.next_ephem_port > 60000:
                self.next_ephem_port = 40000
            if (22, self.local_ip, p) not in self.tcp_map:
                return p
        raise RuntimeError("no ephemeral ports available")

    def close_udp(self, entry: UdpEntry) -> None:
        self.udp_map.pop(entry.key, None)
        try:
            self.udp_by_fd.pop(entry.sock.fileno(), None)
        except Exception:
            pass
        try:
            entry.sock.close()
        except OSError:
            pass

    def close_tcp(self, conn: TcpConn, send_rst: bool = False) -> None:
        if conn.state == "CLOSED":
            return
        peer_port, remote_ip, remote_port = conn.key
        if send_rst:
            self.send_tcp_rst(remote_ip, remote_port, peer_port, conn.snd_nxt, conn.rcv_nxt, True)
        conn.state = "CLOSED"
        self.tcp_map.pop(conn.key, None)
        try:
            self.tcp_by_fd.pop(conn.sock.fileno(), None)
        except Exception:
            pass
        try:
            conn.sock.close()
        except OSError:
            pass
        self.log(f"TCP closed {conn.direction} {bytes_to_ip(remote_ip)}:{remote_port} <-> {self.peer_ip_str}:{peer_port}")

    def handle_slip_packet(self, pkt: bytes) -> None:
        if len(pkt) < 20:
            return
        vhl = pkt[0]
        if (vhl >> 4) != 4:
            return
        ihl = (vhl & 0x0F) * 4
        if ihl < 20 or len(pkt) < ihl:
            return
        total_len = struct.unpack("!H", pkt[2:4])[0]
        if total_len < ihl or total_len > len(pkt):
            return
        if inet_checksum(pkt[:ihl]) != 0:
            self.log("drop bad IPv4 csum")
            return
        pkt = pkt[:total_len]
        proto = pkt[9]
        src_ip = pkt[12:16]
        dst_ip = pkt[16:20]
        payload = pkt[ihl:]
        self.stats["rx_pkts"] += 1

        if src_ip != self.peer_ip:
            return

        if proto == PROTO_ICMP:
            self.handle_icmp(src_ip, dst_ip, payload)
        elif proto == PROTO_UDP:
            self.handle_udp(src_ip, dst_ip, payload)
        elif proto == PROTO_TCP:
            self.handle_tcp(src_ip, dst_ip, payload)

    def handle_icmp(self, src_ip: bytes, dst_ip: bytes, payload: bytes) -> None:
        if len(payload) < 8:
            return
        if inet_checksum(payload) != 0:
            self.log("drop bad ICMP csum")
            return
        icmp_type, code = payload[0], payload[1]
        rest = payload[4:8]
        body = payload[8:]
        self.stats["icmp"] += 1
        if icmp_type == 8 and code == 0:
            reply = build_icmp(0, 0, rest, body)
            self.send_ip(dst_ip, src_ip, PROTO_ICMP, reply)
            self.log(f"ICMP echo reply {bytes_to_ip(dst_ip)} -> {bytes_to_ip(src_ip)} ({len(body)}B)")
        elif icmp_type == 0 and code == 0:
            pid, seq = struct.unpack("!HH", rest)
            if pid == self.ping_id and seq in self.ping_sent_at:
                rtt_ms = (time.monotonic() - self.ping_sent_at.pop(seq)) * 1000.0
                print(
                    f"[proxy] ping reply from {bytes_to_ip(src_ip)} seq={seq} time={rtt_ms:.1f} ms",
                    flush=True,
                )

    def handle_udp(self, src_ip: bytes, dst_ip: bytes, payload: bytes) -> None:
        if len(payload) < 8:
            return
        sport, dport, ulen, _csum = struct.unpack("!HHHH", payload[:8])
        if ulen < 8 or ulen > len(payload):
            return
        data = payload[8:ulen]
        self.stats["udp"] += 1
        key = (sport, dst_ip, dport)
        now = time.monotonic()
        entry = self.udp_map.get(key)
        if entry is None:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            sock.setblocking(False)
            entry = UdpEntry(key=key, sock=sock, last_active=now)
            self.udp_map[key] = entry
            self.udp_by_fd[sock.fileno()] = entry
        entry.last_active = now
        try:
            dst_str = bytes_to_ip(dst_ip)
            send_ip = self.dns_server if (dport == 53 and self.dns_server) else dst_str
            entry.sock.sendto(data, (send_ip, dport))
            if send_ip != dst_str:
                self.log(f"UDP out {sport} -> {dst_str}:{dport} via DNS {send_ip} ({len(data)}B)")
            else:
                self.log(f"UDP out {sport} -> {dst_str}:{dport} ({len(data)}B)")
        except OSError as e:
            self.log(f"UDP send error: {e}")

    def handle_tcp(self, src_ip: bytes, dst_ip: bytes, payload: bytes) -> None:
        if len(payload) < 20:
            return
        sport, dport, seq, ack, data_off_b, flags, wnd, _csum, _urg = struct.unpack(
            "!HHLLBBHHH", payload[:20]
        )
        hdr_len = (data_off_b >> 4) * 4
        if hdr_len < 20 or hdr_len > len(payload):
            return
        if transport_checksum(src_ip, dst_ip, PROTO_TCP, payload) != 0:
            self.log("drop bad TCP csum")
            return
        options = payload[20:hdr_len]
        data = payload[hdr_len:]
        self.stats["tcp"] += 1
        now = time.monotonic()
        key = (sport, dst_ip, dport)
        conn = self.tcp_map.get(key)

        if flags & TCP_RST:
            if conn is not None:
                self.close_tcp(conn)
            return

        if conn is None:
            if (flags & TCP_SYN) and not (flags & TCP_ACK):
                self.open_outbound_tcp(key, seq, wnd, parse_tcp_mss(options), now)
            else:
                self.send_tcp_rst(dst_ip, dport, sport, ack, seq + len(data) + (1 if flags & (TCP_SYN | TCP_FIN) else 0), True)
            return

        conn.last_active = now
        conn.peer_wnd = wnd

        if conn.state == "CONNECTING_HOST":
            # Duplicate SYN while host connect is still pending.
            return

        if conn.state == "SYN_SENT":
            if (flags & TCP_SYN) and (flags & TCP_ACK):
                if ack == ((conn.snd_una + 1) & 0xFFFFFFFF):
                    conn.peer_mss = min(TCP_MSS, max(128, parse_tcp_mss(options)))
                    conn.snd_una = ack
                    conn.syn_acked = True
                    conn.rcv_nxt = (seq + 1) & 0xFFFFFFFF
                    conn.state = "ESTABLISHED"
                    conn.retx_count = 0
                    self.send_tcp_seg(conn, TCP_ACK, conn.snd_nxt)
                    self.log(f"TCP in ESTABLISHED {self.local_ip_str}:{dport} -> {self.peer_ip_str}:{sport} mss={conn.peer_mss}")
            return

        if conn.state == "SYN_RCVD":
            if flags & TCP_SYN:
                # Retransmit SYN-ACK
                mss_opt = struct.pack("!BBH", 2, 4, TCP_MSS)
                self.send_tcp_seg(conn, TCP_SYN | TCP_ACK, conn.snd_una, options=mss_opt)
                return
            if flags & TCP_ACK:
                if ack == ((conn.snd_una + 1) & 0xFFFFFFFF):
                    conn.snd_una = ack
                    conn.syn_acked = True
                    conn.state = "ESTABLISHED"
                    conn.retx_count = 0
                    self.log(f"TCP out ESTABLISHED {self.peer_ip_str}:{sport} -> {bytes_to_ip(dst_ip)}:{dport} mss={conn.peer_mss}")
                else:
                    return

        if conn.state != "ESTABLISHED":
            return

        # Process ACK
        if flags & TCP_ACK:
            max_ack = conn.local_end_seq()
            if seq_gt(ack, conn.snd_una) and seq_le(ack, max_ack):
                delta = (ack - conn.snd_una) & 0xFFFFFFFF
                if conn.syn_sent and not conn.syn_acked and delta > 0:
                    conn.syn_acked = True
                    conn.snd_una = (conn.snd_una + 1) & 0xFFFFFFFF
                    delta -= 1
                if delta > 0 and conn.tx_buf:
                    drop = min(delta, len(conn.tx_buf))
                    del conn.tx_buf[:drop]
                    conn.snd_una = (conn.snd_una + drop) & 0xFFFFFFFF
                    conn.tx_sent = max(0, conn.tx_sent - drop)
                    delta -= drop
                if delta > 0 and conn.fin_sent and not conn.fin_acked:
                    conn.fin_acked = True
                    conn.snd_una = (conn.snd_una + 1) & 0xFFFFFFFF
                    delta -= 1
                conn.retx_count = 0

        # Process incoming payload (in-order only; duplicate/out-of-order triggers dup ACK)
        need_ack = False
        if data:
            if seq == conn.rcv_nxt:
                try:
                    conn.sock.sendall(data)
                except BlockingIOError:
                    # Try partial send; accept only what the host socket took.
                    try:
                        sent = conn.sock.send(data)
                    except OSError:
                        self.close_tcp(conn, send_rst=True)
                        return
                    data = data[:sent]
                except OSError:
                    self.close_tcp(conn, send_rst=True)
                    return
                conn.rcv_nxt = (conn.rcv_nxt + len(data)) & 0xFFFFFFFF
                need_ack = True
            else:
                need_ack = True

        # Process FIN only when it aligns with rcv_nxt
        if (flags & TCP_FIN) and not conn.peer_fin:
            fin_seq = (seq + len(data)) & 0xFFFFFFFF
            if fin_seq == conn.rcv_nxt:
                conn.peer_fin = True
                conn.rcv_nxt = (conn.rcv_nxt + 1) & 0xFFFFFFFF
                need_ack = True
                try:
                    conn.sock.shutdown(socket.SHUT_WR)
                except OSError:
                    pass
                self.log(f"TCP peer FIN {conn.direction} {bytes_to_ip(dst_ip)}:{dport}")

        if need_ack:
            self.send_tcp_seg(conn, TCP_ACK, conn.snd_nxt)

        self.pump_tcp_tx(conn, now)

        if conn.peer_fin and conn.fin_acked:
            self.close_tcp(conn)

    def open_outbound_tcp(
        self, key: Tuple[int, bytes, int], peer_seq: int, peer_wnd: int, peer_mss: int, now: float
    ) -> None:
        sport, dst_ip, dport = key
        dst_str = bytes_to_ip(dst_ip)
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.setblocking(False)
        try:
            to = relay_address() if (dst_str, dport) == RELAY_ADDR else (dst_str, dport)
            err = sock.connect_ex(to)
        except OSError as e:
            sock.close()
            self.send_tcp_rst(dst_ip, dport, sport, 0, (peer_seq + 1) & 0xFFFFFFFF, True)
            self.log(f"TCP out connect error {dst_str}:{dport}: {e}")
            return
        if err not in (0, errno.EINPROGRESS, errno.EALREADY, errno.EWOULDBLOCK):
            sock.close()
            self.send_tcp_rst(dst_ip, dport, sport, 0, (peer_seq + 1) & 0xFFFFFFFF, True)
            self.log(f"TCP out connect failed {dst_str}:{dport}: errno={err}")
            return
        isn = secrets.randbelow(0x7FFFFFFF)
        conn = TcpConn(
            key=key,
            direction="out",
            sock=sock,
            state="CONNECTING_HOST",
            snd_una=isn,
            snd_nxt=isn,
            rcv_nxt=(peer_seq + 1) & 0xFFFFFFFF,
            peer_wnd=peer_wnd,
            peer_mss=min(TCP_MSS, max(128, peer_mss)),
            last_active=now,
            last_tx=now,
        )
        self.tcp_map[key] = conn
        self.tcp_by_fd[sock.fileno()] = conn
        self.log(f"TCP out connecting {self.peer_ip_str}:{sport} -> {dst_str}:{dport}")
        if err == 0:
            self.finish_outbound_connect(conn)

    def finish_outbound_connect(self, conn: TcpConn) -> None:
        err = conn.sock.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR)
        if err != 0:
            self.log(f"TCP out connect SO_ERROR={err}")
            self.close_tcp(conn, send_rst=True)
            return
        conn.state = "SYN_RCVD"
        conn.syn_sent = True
        conn.snd_nxt = (conn.snd_una + 1) & 0xFFFFFFFF
        conn.retx_count = 0
        mss_opt = struct.pack("!BBH", 2, 4, TCP_MSS)
        self.send_tcp_seg(conn, TCP_SYN | TCP_ACK, conn.snd_una, options=mss_opt)

    def accept_ssh_client(self) -> None:
        assert self.ssh_server is not None
        try:
            csock, addr = self.ssh_server.accept()
        except BlockingIOError:
            return
        csock.setblocking(False)
        try:
            eport = self.alloc_ephem_port()
        except RuntimeError:
            csock.close()
            return
        now = time.monotonic()
        isn = secrets.randbelow(0x7FFFFFFF)
        key = (22, self.local_ip, eport)
        conn = TcpConn(
            key=key,
            direction="in",
            sock=csock,
            state="SYN_SENT",
            snd_una=isn,
            snd_nxt=(isn + 1) & 0xFFFFFFFF,
            rcv_nxt=0,
            syn_sent=True,
            last_active=now,
        )
        self.tcp_map[key] = conn
        self.tcp_by_fd[csock.fileno()] = conn
        mss_opt = struct.pack("!BBH", 2, 4, TCP_MSS)
        self.send_tcp_seg(conn, TCP_SYN, conn.snd_una, options=mss_opt)
        print(f"[proxy] SSH client accepted from {addr[0]}:{addr[1]} -> {self.peer_ip_str}:22 (eport {eport})", flush=True)

    def read_host_tcp(self, conn: TcpConn, now: float) -> None:
        if conn.state != "ESTABLISHED" or conn.host_eof:
            return
        # Backpressure: don't buffer too far ahead of peer
        if len(conn.tx_buf) >= 8192:
            return
        try:
            data = conn.sock.recv(2048)
        except BlockingIOError:
            return
        except OSError:
            conn.host_eof = True
            conn.fin_queued = True
            self.pump_tcp_tx(conn, now)
            return
        if not data:
            conn.host_eof = True
            conn.fin_queued = True
        else:
            conn.tx_buf.extend(data)
            conn.last_active = now
        self.pump_tcp_tx(conn, now)

    def pump_tcp_tx(self, conn: TcpConn, now: float) -> None:
        if conn.state != "ESTABLISHED":
            return
        max_inflight = min(TCP_MAX_INFLIGHT, max(conn.peer_mss, conn.peer_wnd))
        while conn.tx_sent < len(conn.tx_buf) and conn.tx_sent < max_inflight:
            avail = min(conn.peer_mss, len(conn.tx_buf) - conn.tx_sent, max_inflight - conn.tx_sent)
            if avail <= 0:
                break
            chunk = bytes(conn.tx_buf[conn.tx_sent : conn.tx_sent + avail])
            seq = (conn.snd_una + conn.tx_sent) & 0xFFFFFFFF
            flags = TCP_ACK | (TCP_PSH if conn.tx_sent + avail == len(conn.tx_buf) else 0)
            self.send_tcp_seg(conn, flags, seq, payload=chunk)
            conn.tx_sent += avail
            conn.snd_nxt = (conn.snd_una + conn.tx_sent) & 0xFFFFFFFF
        if conn.fin_queued and not conn.fin_sent and conn.tx_sent == len(conn.tx_buf):
            fin_seq = (conn.snd_una + len(conn.tx_buf)) & 0xFFFFFFFF
            self.send_tcp_seg(conn, TCP_FIN | TCP_ACK, fin_seq)
            conn.fin_sent = True
            conn.snd_nxt = (fin_seq + 1) & 0xFFFFFFFF

    def check_timers(self, now: float) -> None:
        # UDP idle cleanup
        for entry in list(self.udp_map.values()):
            if now - entry.last_active > UDP_IDLE_SEC:
                self.close_udp(entry)

        # TCP retransmit & timeouts
        for conn in list(self.tcp_map.values()):
            if conn.state == "CONNECTING_HOST":
                if now - conn.last_active > TCP_CONNECT_SEC:
                    self.close_tcp(conn, send_rst=True)
                continue
            if conn.state in ("SYN_SENT", "SYN_RCVD"):
                if now - conn.last_tx >= TCP_RETX_SEC:
                    if conn.retx_count >= 5:
                        self.close_tcp(conn, send_rst=(conn.state == "SYN_RCVD"))
                        continue
                    conn.retx_count += 1
                    mss_opt = struct.pack("!BBH", 2, 4, TCP_MSS)
                    flags = TCP_SYN if conn.state == "SYN_SENT" else (TCP_SYN | TCP_ACK)
                    self.send_tcp_seg(conn, flags, conn.snd_una, options=mss_opt)
                continue
            if conn.state == "ESTABLISHED":
                if conn.tx_sent > 0 or (conn.fin_sent and not conn.fin_acked):
                    if now - conn.last_tx >= TCP_RETX_SEC:
                        if conn.retx_count >= TCP_MAX_RETX:
                            self.close_tcp(conn, send_rst=True)
                            continue
                        conn.retx_count += 1
                        if conn.tx_sent > 0:
                            chunk = bytes(conn.tx_buf[: min(conn.peer_mss, conn.tx_sent)])
                            self.send_tcp_seg(conn, TCP_ACK | TCP_PSH, conn.snd_una, payload=chunk)
                        elif conn.fin_sent and not conn.fin_acked:
                            self.send_tcp_seg(conn, TCP_FIN | TCP_ACK, conn.snd_una)
                elif now - conn.last_active > TCP_IDLE_SEC:
                    self.close_tcp(conn, send_rst=True)

    def run(self) -> None:
        if self.do_ping:
            self.send_icmp_ping()
        last_ping = time.monotonic()
        last_timer = last_ping

        while self.running:
            now = time.monotonic()
            rlist = []
            wlist = []
            link_fd = self.link.fileno()
            if link_fd is not None:
                rlist.append(link_fd)
            if self.ssh_server is not None:
                rlist.append(self.ssh_server.fileno())
            for entry in self.udp_map.values():
                rlist.append(entry.sock.fileno())
            for conn in self.tcp_map.values():
                fd = conn.sock.fileno()
                if conn.state == "CONNECTING_HOST":
                    wlist.append(fd)
                elif conn.state == "ESTABLISHED" and not conn.host_eof and len(conn.tx_buf) < 8192:
                    rlist.append(fd)

            wait = self.link.flush(now)
            timeout = wait if wait > 0 else 0.05
            if link_fd is None:
                timeout = min(timeout, 0.01)

            try:
                rfds, wfds, _ = select.select(rlist, wlist, [], timeout)
            except (InterruptedError, OSError):
                continue

            now = time.monotonic()

            if link_fd is None or link_fd in rfds:
                try:
                    raw = self.link.read()
                except Exception as e:
                    print(f"[proxy] link error: {e}", flush=True)
                    break
                if raw:
                    for pkt in self.decoder.feed(raw):
                        self.handle_slip_packet(pkt)

            if self.ssh_server is not None and self.ssh_server.fileno() in rfds:
                self.accept_ssh_client()

            for fd in wfds:
                conn = self.tcp_by_fd.get(fd)
                if conn is not None and conn.state == "CONNECTING_HOST":
                    self.finish_outbound_connect(conn)

            for fd in rfds:
                uentry = self.udp_by_fd.get(fd)
                if uentry is not None:
                    try:
                        data, addr = uentry.sock.recvfrom(2048)
                    except OSError:
                        continue
                    uentry.last_active = now
                    sport, dst_ip, dport = uentry.key
                    udp_seg = build_udp(dst_ip, self.peer_ip, dport, sport, data)
                    self.send_ip(dst_ip, self.peer_ip, PROTO_UDP, udp_seg)
                    self.log(f"UDP in {addr[0]}:{addr[1]} -> {sport} ({len(data)}B)")
                    continue
                conn = self.tcp_by_fd.get(fd)
                if conn is not None:
                    self.read_host_tcp(conn, now)

            if now - last_timer >= 0.25:
                self.check_timers(now)
                last_timer = now

            self.link.flush(time.monotonic())

        for conn in list(self.tcp_map.values()):
            self.close_tcp(conn)
        for entry in list(self.udp_map.values()):
            self.close_udp(entry)
        if self.ssh_server is not None:
            self.ssh_server.close()
        self.link.close()
        print(
            f"[proxy] stopped (rx={self.stats['rx_pkts']} tx={self.stats['tx_pkts']} "
            f"icmp={self.stats['icmp']} udp={self.stats['udp']} tcp={self.stats['tcp']})",
            flush=True,
        )


def parse_host_port(spec: str) -> Tuple[str, int]:
    host, port_s = spec.rsplit(":", 1)
    ipaddress.ip_address(host)
    return host, int(port_s)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bt-addr", help="Bluetooth MAC address of RoadTunes (RFCOMM)")
    ap.add_argument("--channel", type=int, default=3, help="RFCOMM channel (default: 3 = RoadTunes Dev B)")
    ap.add_argument("--serial", help="Serial device fallback (e.g. /dev/rfcomm0)")
    ap.add_argument("--usb", metavar="PID", type=lambda v: int(v, 16),
                    help="USB cable: product ID 0002 (1390) or 0004 (350, 200); uses 10.0.1.1/10.0.1.2")
    ap.add_argument("--baud", type=int, default=115200, help="Serial baud rate")
    ap.add_argument("--local-ip", default="10.0.0.1", help="Proxy gateway IP (default: 10.0.0.1)")
    ap.add_argument("--peer-ip", default="10.0.0.2", help="nuvi 1390 SLIP IP (default: 10.0.0.2)")
    ap.add_argument("--dns-server", default="auto", help="Redirect UDP/53 to this DNS IP ('auto'=/etc/resolv.conf, ''=direct)")
    ap.add_argument("--ssh-listen", default="127.0.0.1:2222", help="Listen host:port forwarded to peer:22 ('' to disable)")
    ap.add_argument("--ping", action="store_true", help="Send ICMP echo request to peer on startup")
    ap.add_argument("--verbose", action="store_true", help="Log packet summaries")
    ap.add_argument("--mkpasswd", nargs="+", metavar="USER [PASSWORD]",
                    help="Print a NuttX /mnt/garmin/.passwd line and exit (prompts for the password if omitted, "
                         "which keeps it out of shell history)")
    args = ap.parse_args()

    if args.mkpasswd:
        if len(args.mkpasswd) > 2:
            ap.error("--mkpasswd takes USER [PASSWORD]")
        user = args.mkpasswd[0]
        if len(args.mkpasswd) == 2:
            password = args.mkpasswd[1]
        else:
            import getpass
            password = getpass.getpass(f"Password for {user}: ")
            if getpass.getpass("Again: ") != password:
                ap.error("passwords do not match")
        try:
            print(mkpasswd_line(user, password))
        except ValueError as e:
            print(f"error: {e}", file=sys.stderr)
            return 2
        return 0

    if not args.bt_addr and not args.serial and args.usb is None:
        ap.error("provide --bt-addr, --serial or --usb (or --mkpasswd)")

    dns_server = detect_system_dns() if args.dns_server == "auto" else (args.dns_server or None)
    ssh_listen = parse_host_port(args.ssh_listen) if args.ssh_listen else None
    if args.usb is not None:
        if args.local_ip == "10.0.0.1" and args.peer_ip == "10.0.0.2":
            args.local_ip, args.peer_ip = "10.0.1.1", "10.0.1.2"
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
        import usbshare
        usbshare.hold()
        link = UsbLink(args.usb)
    else:
        link = StreamLink(args.bt_addr, args.channel, args.serial, args.baud)
    print(f"[proxy] connected (peer={args.peer_ip}, gw={args.local_ip}, dns={dns_server or 'direct'})", flush=True)
    proxy = SlipProxy(link, args.local_ip, args.peer_ip, ssh_listen, args.ping, args.verbose, dns_server=dns_server)

    def _stop(_sig, _frame):
        proxy.running = False

    signal.signal(signal.SIGINT, _stop)
    signal.signal(signal.SIGTERM, _stop)
    proxy.run()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
