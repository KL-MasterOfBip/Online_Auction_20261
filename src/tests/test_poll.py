"""Exercise the real poll loop over TCP with short deadlines and isolated data."""
from contextlib import ExitStack
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import unittest

SRC = Path(__file__).resolve().parents[1]


class PollTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        work = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            self.port = probe.getsockname()[1]
        sources = sorted(p for p in SRC.glob('*.c') if p.name not in ('client.c', 'test_core.c'))
        subprocess.run(['gcc', '-std=c11', '-Wall', '-Wextra', f'-DPORT={self.port}',
                        '-DBID_IDLE_MS=200', '-DBID_CALL_INTERVAL_MS=100',
                        '-DAUCTION_STOP_MS=800', '-DCLIENT_IDLE_TIMEOUT_MS=2800',
                        *sources, '-o', work / 'server'], check=True)
        self.client = work / 'client'
        subprocess.run(['gcc', '-std=c11', SRC / 'client.c', '-o', self.client], check=True)
        server = stack.enter_context(subprocess.Popen([work / 'server'], cwd=work,
                                                       stdout=subprocess.DEVNULL))
        stack.callback(server.terminate)

        def connect():
            sock = socket.create_connection(('127.0.0.1', self.port), 4)
            with sock:
                stream = stack.enter_context(sock.makefile('rwb', buffering=0))
            self.assertEqual(stream.readline(), b'OK Connected to auction server\n')
            return stream

        self.connect = connect
        for _ in range(100):
            if server.poll() is not None:
                self.fail('Server stopped during startup')
            try:
                self.owner = connect()
                return
            except ConnectionRefusedError:
                time.sleep(.02)
        self.fail('Server startup timeout')

    def expect(self, peer, *prefixes):
        for prefix in prefixes:
            line = peer.readline().decode().strip()
            self.assertTrue(line.startswith(prefix), (prefix, line))

    def test_slot_reuse_and_eof(self):
        middle = self.connect()
        last = self.connect()
        last.write(b'PI')
        middle.write(b'REGISTER\n')
        self.expect(middle, 'New username:')
        middle.close()
        last.write(b'NG\nPING\n')
        self.expect(last, 'OK PONG', 'OK PONG')
        new = self.connect()
        new.write(b'PING\n')
        self.expect(new, 'OK PONG')
        result = subprocess.run([self.client, '127.0.0.1', str(self.port)],
                                input=b'PING\n' * 300, capture_output=True,
                                check=True, timeout=4)
        self.assertEqual(result.stdout.count(b'OK PONG\n'), 300)

    def test_deadlines_without_input(self):
        owner, buyer = self.owner, self.connect()
        owner.write(b'REGISTER alice pw\nLOGIN alice pw\nCREATE_ROOM Shop\nJOIN_ROOM 1\n'
                    b'ADD_ITEM A 100000 500000\nADD_ITEM B 100000 500000\n')
        self.expect(owner, 'OK Account', 'OK Login', 'OK ROOM_CREATED', 'OK JOINED_ROOM',
                    'AUCTION_STATUS', 'OK ITEM_ADDED', 'OK ITEM_ADDED')
        buyer.write(b'REGISTER bob pw\nLOGIN bob pw\nJOIN_ROOM 1\n')
        self.expect(buyer, 'OK Account', 'OK Login', 'OK JOINED_ROOM', 'AUCTION_STATUS')
        self.expect(owner, 'EVENT MEMBER_JOINED')
        owner.write(b'START_AUCTION 2 1\n')
        self.expect(owner, 'OK AUCTION_STARTED 2')
        self.expect(buyer, 'EVENT ITEM_STARTED 2')
        buyer.write(b'BID 2 110000\n')
        self.expect(buyer, 'OK BID_ACCEPTED')
        self.expect(owner, 'EVENT BID_PLACED')
        for peer in (owner, buyer):
            for call in ('once', 'twice', 'three times'):
                self.expect(peer, 'EVENT AUCTION_CALL 2 110000 VND, Going ' + call)
            self.expect(peer, 'EVENT ITEM_SOLD 2 bob', 'EVENT AUCTION_STOPPED 1 REASON NEXT_ITEM_TIMEOUT')
        owner.write(b'START_AUCTION 1\n')
        self.expect(owner, 'OK AUCTION_STARTED 1',
                    'EVENT AUCTION_STOPPED 1 REASON NO_BIDS', 'EVENT MEMBER_LEFT bob')
        self.expect(buyer, 'EVENT ITEM_STARTED 1', 'EVENT AUCTION_STOPPED 1 REASON NO_BIDS')
        self.assertEqual(buyer.readline(), b'')
        owner.write(b'START_AUCTION 1\n')
        self.expect(owner, 'OK AUCTION_STARTED 1')


if __name__ == '__main__':
    unittest.main(verbosity=2)
