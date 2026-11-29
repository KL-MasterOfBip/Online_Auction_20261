# Auction server tests

Run from `src/`:

```sh
make test       # core unit tests + nonblocking-send/slow-client test
make coverage   # gcov line/branch/call coverage for test_core.c, user.c, room.c, item.c
```

Start the server in another terminal before running the concurrent TCP smoke/load test:

```sh
make
./auction_server
```

Then run:

```sh
python3 tests/load_test.py --host 127.0.0.1 --port 8080 --clients 50
```

The load test opens N concurrent connections, checks the greeting and `PING`/`PONG`, and reports success rate and response latency. It is a smoke/load test, not a benchmark of auction throughput under production traffic.

`test_core.c` builds with shortened auction timer constants so timer behavior can be tested without waiting for the production intervals. `test_send.c` uses a socket pair with a deliberately small send buffer to verify that a slow reader is shut down rather than blocking the server.
