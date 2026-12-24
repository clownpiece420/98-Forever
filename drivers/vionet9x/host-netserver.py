#!/usr/bin/env python3
"""
Localhost TCP throughput & bit-exact integrity server for Windows 98 SE VirtIO-Net benchmarking.
Listens strictly on 127.0.0.1:19898 (reachable from QEMU -netdev user guest at 10.0.2.2:19898).

Protocol (4-byte ASCII command + 4-byte LE uint32 size + 4-byte LE uint32 seed):
  - "TXOK": receive `size` bytes, verify deterministic xorshift32(seed) stream, reply 4B "OK\0\0" or "ER\0\0"
  - "RXOK": generate & send `size` bytes of deterministic xorshift32(seed) stream
  - "ECHO": echo `size` bytes back exactly as received (chunk-by-chunk bidirectional stress)
"""
import socket
import struct
import sys
import threading
import time


def gen_xorshift_chunk(st: int, nbytes: int):
    """Fast vectorized-ish Python xorshift32 chunk generator matching C exactly."""
    out = bytearray(nbytes)
    n32 = nbytes >> 2
    mv = memoryview(out)
    # Use local vars for speed
    x = st
    vals = [0] * n32
    for i in range(n32):
        x = (x ^ ((x << 13) & 0xFFFFFFFF)) & 0xFFFFFFFF
        x = (x ^ (x >> 17)) & 0xFFFFFFFF
        x = (x ^ ((x << 5) & 0xFFFFFFFF)) & 0xFFFFFFFF
        vals[i] = x
    struct.pack_into(f"<{n32}I", out, 0, *vals)
    rem = nbytes & 3
    if rem:
        for i in range(n32 << 2, nbytes):
            x = (x ^ ((x << 13) & 0xFFFFFFFF)) & 0xFFFFFFFF
            x = (x ^ (x >> 17)) & 0xFFFFFFFF
            x = (x ^ ((x << 5) & 0xFFFFFFFF)) & 0xFFFFFFFF
            out[i] = x & 0xFF
    return bytes(out), x


def recv_exact(conn: socket.socket, n: int) -> bytes:
    chunks = []
    got = 0
    while got < n:
        d = conn.recv(min(65536, n - got))
        if not d:
            raise EOFError(f"Short read {got}/{n}")
        chunks.append(d)
        got += len(d)
    return b"".join(chunks)


def handle_client(conn: socket.socket, addr):
    try:
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        hdr = recv_exact(conn, 12)
        cmd = hdr[:4]
        size, seed = struct.unpack("<II", hdr[4:12])
        st = (seed | 1) & 0xFFFFFFFF

        if cmd == b"TXOK":
            rem = size
            bad = False
            while rem > 0:
                chunk_n = min(65536, rem)
                got = recv_exact(conn, chunk_n)
                exp, st = gen_xorshift_chunk(st, chunk_n)
                if got != exp:
                    bad = True
                    print(f"[host-net] TXOK MISMATCH at rem={rem}", flush=True)
                    break
                rem -= chunk_n
            conn.sendall(b"ER\0\0" if bad else b"OK\0\0")

        elif cmd == b"RXOK":
            rem = size
            while rem > 0:
                chunk_n = min(65536, rem)
                buf, st = gen_xorshift_chunk(st, chunk_n)
                conn.sendall(buf)
                rem -= chunk_n

        elif cmd == b"ECHO":
            rem = size
            while rem > 0:
                d = conn.recv(min(65536, rem))
                if not d:
                    break
                conn.sendall(d)
                rem -= len(d)
        else:
            print(f"[host-net] Unknown cmd {cmd!r}", flush=True)
    except Exception as e:
        print(f"[host-net] client {addr} err: {e}", flush=True)
    finally:
        conn.close()


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 19898
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(32)
    print(f"[host-net] Listening on 127.0.0.1:{port} (guest connects to 10.0.2.2:{port})", flush=True)
    while True:
        conn, addr = srv.accept()
        t = threading.Thread(target=handle_client, args=(conn, addr), daemon=True)
        t.start()


if __name__ == "__main__":
    main()
