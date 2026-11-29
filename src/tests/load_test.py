#!/usr/bin/env python3
"""Basic concurrent TCP smoke/load test for the auction server."""
import argparse
import concurrent.futures
import socket
import statistics
import time


def one_client(host, port, timeout):
    started = time.perf_counter()
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        greeting = sock.recv(2048)
        if b"OK Connected" not in greeting:
            raise RuntimeError(f"unexpected greeting: {greeting!r}")
        sock.sendall(b"PING\n")
        response = b""
        while b"OK PONG\n" not in response:
            chunk = sock.recv(2048)
            if not chunk:
                raise RuntimeError("server closed before PONG")
            response += chunk
        return (time.perf_counter() - started) * 1000.0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--clients", type=int, default=50)
    parser.add_argument("--timeout", type=float, default=5.0)
    args = parser.parse_args()
    if args.clients < 1:
        parser.error("--clients must be positive")

    latencies, errors = [], []
    started = time.perf_counter()
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.clients) as pool:
        futures = [pool.submit(one_client, args.host, args.port, args.timeout)
                   for _ in range(args.clients)]
        for future in concurrent.futures.as_completed(futures):
            try:
                latencies.append(future.result())
            except Exception as exc:  # report individual client failures
                errors.append(str(exc))
    elapsed = time.perf_counter() - started

    print(f"Target: {args.host}:{args.port}")
    print(f"Clients: {args.clients}; succeeded: {len(latencies)}; failed: {len(errors)}")
    print(f"Success rate: {100.0 * len(latencies) / args.clients:.1f}%")
    print(f"Total elapsed: {elapsed:.3f}s")
    if latencies:
        print(f"Latency ms: min={min(latencies):.2f}, median={statistics.median(latencies):.2f}, "
              f"mean={statistics.mean(latencies):.2f}, max={max(latencies):.2f}")
    for error in errors[:10]:
        print(f"ERROR: {error}")
    return 0 if not errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
