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

    def test_item_details(self):
        peer = self.owner
        peer.write(b'MORE_INF_ITEM 1\nREGISTER alice pw\nLOGIN alice pw\nCREATE_ROOM Shop\nJOIN_ROOM 1\n'
                   b'ADD_ITEM Laptop 100 200 "RAM 16 GB"\nADD_ITEM\nMouse\n50\n80\nWireless mouse\n'
                   b'MORE_INF_ITEM 1\nMORE_INF_ITEM\nxyz\n999\n2\nLIST_ITEMS\n')
        self.expect(peer, 'ERROR Not logged in', 'OK Account', 'OK Login', 'OK ROOM_CREATED',
                    'OK JOINED_ROOM', 'AUCTION_STATUS', 'OK ITEM_ADDED', 'Item name:',
                    'Start price:', 'Buy now price:', 'Item detail:', 'OK ITEM_ADDED',
                    'OK ITEM_DETAIL 1 Laptop', 'DETAIL RAM 16 GB', 'Item ID:',
                    'ERROR Invalid item ID', 'Item ID:', 'ERROR Item not found', 'Item ID:',
                    'OK ITEM_DETAIL 2 Mouse', 'DETAIL Wireless mouse', 'OK ITEM_LIST')
        for detail in (b'RAM 16 GB', b'Wireless mouse'):
            line = peer.readline()
            self.assertTrue(line.startswith(b'ITEM '))
            self.assertNotIn(detail, line)
        self.expect(peer, 'END_ITEM_LIST')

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

    def test_start_in_current_room(self):
        owner = self.owner
        owner.write(b'REGISTER alice pw\nLOGIN alice pw\nCREATE_ROOM A\nCREATE_ROOM B\n'
                    b'START_AUCTION\nSTART_AUCTION f\nJOIN_ROOM 1\nADD_ITEM A 10 20\n'
                    b'LEAVE_ROOM\nJOIN_ROOM 2\nADD_ITEM B 30 40\n'
                    b'START_AUCTION 1\nSTART_AUCTION f 1\nSTART_AUCTION\nf\n')
        self.expect(owner, 'OK Account', 'OK Login', 'OK ROOM_CREATED', 'OK ROOM_CREATED',
                    'ERROR Not in a room', 'ERROR Not in a room', 'OK JOINED_ROOM A',
                    'AUCTION_STATUS', 'OK ITEM_ADDED', 'OK LEFT_ROOM', 'OK JOINED_ROOM B',
                    'AUCTION_STATUS', 'OK ITEM_ADDED', 'ERROR Items must belong',
                    'ERROR Invalid command or arguments', 'Item IDs', 'OK AUCTION_STARTED 2 B')

    def test_stop_in_current_room(self):
        owner = self.owner
        owner.write(b'REGISTER alice pw\nLOGIN alice pw\nCREATE_ROOM A\nJOIN_ROOM 1\n'
                    b'ADD_ITEM A 10 20\nSTART_AUCTION f\nLEAVE_ROOM\nSTOP_AUCTION\n'
                    b'CREATE_ROOM B\nJOIN_ROOM 2\nSTOP_AUCTION\nLEAVE_ROOM\nJOIN_ROOM 1\n'
                    b'STOP_AUCTION 1\nSTOP_AUCTION\nn\nSTOP_AUCTION\ny\n')
        self.expect(owner, 'OK Account', 'OK Login', 'OK ROOM_CREATED', 'OK JOINED_ROOM',
                    'AUCTION_STATUS', 'OK ITEM_ADDED', 'OK AUCTION_STARTED', 'OK LEFT_ROOM',
                    'ERROR Not in a room', 'OK ROOM_CREATED', 'OK JOINED_ROOM', 'AUCTION_STATUS',
                    'ERROR No auction is running', 'OK LEFT_ROOM', 'OK JOINED_ROOM',
                    'AUCTION_STATUS ITEM', 'ERROR Invalid command or arguments', 'Stop auction?',
                    'OK STOP_AUCTION_CANCELLED', 'Stop auction?', 'OK AUCTION_STOPPED')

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
