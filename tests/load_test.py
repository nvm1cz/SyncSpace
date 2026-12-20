"""From the project root: make && python3 -B tests/load_test.py
Only launches a local test server with temporary storage. No external target.
"""
from concurrent.futures import ThreadPoolExecutor
from math import ceil
from tempfile import TemporaryDirectory
from threading import Barrier, BrokenBarrierError
from time import perf_counter

from test_connection import launch_server, line

ROUNDS = 50
COMMANDS = [(b"PING\n", b"OK|PONG\n"),
            (b"LIST_GROUPS\n", b"OK|GROUPS|0\nEND\n")]


def transfer(sock, gid, j, data):
    name = f"data{j // 2}.bin"
    if j % 2 == 0:
        sock.sendall(f"UPLOAD|{gid}|{name}|{len(data)}\n".encode())
        if line(sock) != b"READY\n":
            raise ValueError("upload refused")
        sock.sendall(data)
        if line(sock) != b"OK|UPLOAD\n":
            raise ValueError("upload failed")
    else:
        sock.sendall(f"DOWNLOAD|{gid}|{name}\n".encode())
        if line(sock) != f"FILE|{len(data)}\n".encode():
            raise ValueError("wrong size")
        buf = bytearray()
        while len(buf) < len(data):
            chunk = sock.recv(len(data) - len(buf))
            if not chunk:
                raise EOFError("short file")
            buf.extend(chunk)
        if buf != data:
            raise ValueError("file mismatch")


def run(n, files=False):
    rounds = 10 if files else ROUNDS
    with TemporaryDirectory() as folder, launch_server(folder) as (_, connect):
        started = []
        ready = Barrier(n + 1, action=lambda: started.append(perf_counter()), timeout=60)

        def worker(i):
            samples = []
            try:
                with connect() as sock:
                    for verb in ("REGISTER", "LOGIN"):
                        sock.sendall(f"{verb}|demo{i}|test\n".encode())
                        if not line(sock).startswith(f"OK|{verb}|".encode()):
                            raise ValueError("setup failed")
                    if files:
                        sock.sendall(b"CREATE_GROUP|demo\n")
                        answer = line(sock)
                        if not answer.startswith(b"OK|GROUP|"):
                            raise ValueError("group setup failed")
                        gid = int(answer.split(b"|")[2])
                        data = bytes([i]) * 65536
                    ready.wait()
                    for j in range(rounds):
                        cmd, expected = COMMANDS[j % len(COMMANDS)]
                        start = perf_counter()
                        if files:
                            transfer(sock, gid, j, data)
                            samples.append((perf_counter() - start) * 1000)
                            continue
                        sock.sendall(cmd)
                        reply = line(sock)
                        if reply == b"OK|GROUPS|0\n":
                            reply += line(sock)
                        if reply != expected:
                            raise ValueError(f"unexpected response {reply!r}")
                        samples.append((perf_counter() - start) * 1000)
            except Exception as exc:
                ready.abort()
                print(f"client {i}: {exc!r}")
            return samples

        with ThreadPoolExecutor(max_workers=n) as pool:
            jobs = [pool.submit(worker, i) for i in range(n)]
            try:
                ready.wait()
            except BrokenBarrierError:
                print(f"{n} clients: setup failed")
                return n * rounds
            start = started[0]
            samples = [x for job in jobs for x in job.result()]
            elapsed = perf_counter() - start
        samples.sort()
        missing = n * rounds - len(samples)
        p95 = samples[ceil(len(samples) * .95) - 1] if samples else float("nan")
        print(f"{n:2} clients | {len(samples)}/{n*rounds} OK | failed/skipped {missing} "
              f"| {len(samples)/elapsed:.1f} req/s | p95 {p95:.2f} ms")
        return missing


if __name__ == "__main__":
    print("Local TCP | PING + LIST_GROUPS | setup excluded")
    failures = sum(run(n) for n in (1, 10, 32, 50))
    print("Local TCP | UPLOAD + DOWNLOAD | 64 KiB per file | one group per client")
    failures += run(10, files=True)
    raise SystemExit(int(failures > 0))
