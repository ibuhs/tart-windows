"""Relay one authenticated Windows camera consumer to the local frame producer."""
import hmac
import ipaddress
import selectors
import socket
import ssl
import sys
import time
from pathlib import Path

FRAME_BYTES = 640 * 480 * 3 // 2
FPS = 15
state = Path(sys.argv[1])
host_ip = ipaddress.IPv4Address((state / "host-ip").read_text().strip())
if not host_ip.is_private or host_ip.is_unspecified or host_ip.is_loopback:
    raise ValueError("Expected the Mac address on the VM's private network")
token = (state / "token").read_text().strip()
if len(token) != 64 or any(c not in "0123456789abcdef" for c in token):
    raise ValueError("Invalid pairing data")
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.minimum_version = ssl.TLSVersion.TLSv1_2
context.load_cert_chain(state / "server.pem", state / "server.key")
incoming = sys.stdin.buffer
events = sys.stdout.buffer

def event(message):
    events.write(message + b"\n")
    events.flush()

def stream(client):
    expected = ("TARTCAM1 " + token + "\n").encode("ascii")
    hello = bytearray()
    while len(hello) < len(expected):
        chunk = client.recv(len(expected) - len(hello))
        if not chunk:
            return
        hello.extend(chunk)
    if not hmac.compare_digest(bytes(hello), expected):
        return
    event(b"OPEN")
    sent = 0
    producer_time = socket_time = sleep_time = 0.0
    started = time.monotonic()
    try:
        deadline = time.monotonic()
        while True:
            tick = time.monotonic()
            event(b"FRAME")
            frame = incoming.read(FRAME_BYTES)
            if len(frame) != FRAME_BYTES:
                raise SystemExit(0)
            ready = time.monotonic()
            producer_time += ready - tick
            client.sendall(frame)
            socket_time += time.monotonic() - ready
            sent += 1
            deadline += 1 / FPS
            now = time.monotonic()
            if deadline > now:
                time.sleep(deadline - now)
                sleep_time += time.monotonic() - now
            else:
                deadline = now
    finally:
        event(b"CLOSE")
        print(f"Video stream closed after {sent} frames in {time.monotonic() - started:.2f}s (producer {producer_time:.2f}s, transport {socket_time:.2f}s, pacing {sleep_time:.2f}s).", file=sys.stderr, flush=True)

with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((str(host_ip), 47838))
    listener.listen(4)
    event(b"READY")
    # The control pipe closes if the Mac app exits, including an unexpected exit.
    with selectors.DefaultSelector() as poller:
        poller.register(listener, selectors.EVENT_READ)
        poller.register(incoming, selectors.EVENT_READ)
        while True:
            for key, _ in poller.select():
                if key.fileobj is incoming:
                    sys.exit(0)
                conn, _ = listener.accept()
                with conn:
                    conn.settimeout(2.5)
                    try:
                        with context.wrap_socket(conn, server_side=True) as tls:
                            stream(tls)
                    except (OSError, ssl.SSLError):
                        pass
