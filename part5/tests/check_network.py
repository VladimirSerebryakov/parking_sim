#!/usr/bin/env python3
"""Приёмка UDP и воспроизводимые сетевые сбои. Общие предметные сценарии взяты из part4."""
import argparse
import contextlib
import heapq
import os
from pathlib import Path
import select
import signal
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'part4/tests'))
import check_network as previous

MAGIC = 0x504b3501
HEADER = struct.Struct('!IIIIQQQ')
HELLO, WELCOME, ARRIVE, STATE, LEAVE, PLAN, PLAN_REPLY, SNAPSHOT, STOP, ACK, DETACH, ERROR, PING, PONG = range(1, 15)
BIN = ROOT / 'build/bin/part5'
LOGS = None
until = previous.until


def packet(kind, body=b'', seq=1, server=0, client=123, token=0):
    body = body.encode() if isinstance(body, str) else body
    return HEADER.pack(MAGIC, kind, len(body), seq, server, client, token) + body


def unpack(data):
    magic, kind, size, seq, server, client, token = HEADER.unpack_from(data)
    assert magic == MAGIC and len(data) == HEADER.size + size and len(data) <= 1200
    return kind, data[HEADER.size:], seq, server, client, token


class Raw:
    def __init__(self, port, role=1, number=1, nonce=None):
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.connect(('127.0.0.1', int(port)))
        self.socket.settimeout(.1)
        self.nonce = nonce or (time.monotonic_ns() & ((1 << 63) - 1))
        self.server = self.token = self.seq = 0
        self.reply = self.call(HELLO, f'{role} {number}')

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.socket.close()

    def call(self, kind, body=b'', timeout=3):
        self.seq += 1
        wire = packet(kind, body, self.seq, self.server, self.nonce, self.token)
        self.last = wire
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self.socket.send(wire)
            try:
                reply = unpack(self.socket.recv(65536))
            except socket.timeout:
                continue
            if reply[4] != self.nonce or (reply[2] != self.seq and reply[0] != STOP):
                continue
            self.server, self.token = reply[3], reply[5]
            return reply
        raise AssertionError('нет ответа UDP')


class Proxy:
    """Один входной порт, отдельный upstream для каждого клиента; порядок ошибок фиксирован."""
    def __init__(self, port, chaos=False, stop_loss=0, blackhole=False):
        self.target = ('127.0.0.1', int(port))
        self.front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.front.bind(('127.0.0.1', 0))
        self.port = str(self.front.getsockname()[1])
        self.flows = {}
        self.clients = {}
        self.seen = set()
        self.delayed = []
        self.counter = 0
        self.chaos, self.stop_loss, self.blackhole = chaos, stop_loss, blackhole
        self.delay_detach = 0
        self.events = []
        self.stopping = threading.Event()
        self.error = None
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def forward(self, sock, address, data, direction, flow):
        self.counter += 1
        kind, body, seq, _, _, _ = unpack(data)
        self.events.append((direction, kind, seq, len(data)))
        if self.blackhole:
            return
        if direction == 'request' and kind == DETACH and self.delay_detach:
            heapq.heappush(self.delayed, (time.monotonic() + self.delay_detach, self.counter, sock, address, data))
            return
        if direction == 'reply' and kind == STOP and self.stop_loss:
            self.stop_loss -= 1
            return
        key = (flow, direction, kind)
        if self.chaos and key not in self.seen:
            self.seen.add(key)
            return  # Первый пакет каждого типа теряется в обоих направлениях.
        sock.sendto(data, address)
        if self.chaos:
            # Дубликат старого ответа приходит после более нового; память очереди ограничена тестом.
            heapq.heappush(self.delayed, (time.monotonic() + .07, self.counter, sock, address, data))

    def run(self):
        try:
            while not self.stopping.is_set():
                ready, _, _ = select.select([self.front, *self.clients], [], [], .01)
                for sock in ready:
                    data, address = sock.recvfrom(65536)
                    if sock is self.front:
                        if address not in self.flows:
                            upstream = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                            upstream.bind(('127.0.0.1', 0))
                            self.flows[address] = upstream
                            self.clients[upstream] = address
                        self.forward(self.flows[address], self.target, data, 'request', address)
                    else:
                        self.forward(self.front, self.clients[sock], data, 'reply', self.clients[sock])
                while self.delayed and self.delayed[0][0] <= time.monotonic():
                    _, _, sock, address, data = heapq.heappop(self.delayed)
                    sock.sendto(data, address)
        except Exception as error:
            self.error = error

    def close(self):
        self.stopping.set()
        self.thread.join(timeout=2)
        for sock in [self.front, *self.clients]:
            sock.close()
        if self.error:
            raise self.error


class Run(previous.Run):
    def __init__(self, folder, *args):
        self.folder = Path(folder)
        self.log = self.folder / 'parking.txt'
        self.processes, self.files = [], []
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind(('127.0.0.1', 0))
            self.port = str(probe.getsockname()[1])
        self.server = self.spawn('parking_server', '0.0.0.0', self.port,
            '-d', '10', '-t', '0', '-R', '7', '-r', '1', '-l', '0', '-s', '0',
            '-c', '3', '-C', '0', '-S', '0', '-a', '0', '-b', '0', '-p', '100', '-P', '100',
            '-q', '10', '-w', '500', '-L', self.log, *args)
        until(lambda: 'Параметры:' in self.text() or self.server.poll() is not None)

    def raw(self, role=1, number=1):
        return Raw(self.port, role, number)


class NetworkTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp(prefix=self._testMethodName + '-', dir=LOGS))
        self.runs, self.proxies = [], []

    def run_model(self, *args):
        folder = self.folder / str(len(self.runs)); folder.mkdir()
        run = Run(folder, *args); self.runs.append(run)
        return run

    def proxy(self, run, **args):
        proxy = Proxy(run.port, **args); self.proxies.append(proxy)
        return proxy

    def tearDown(self):
        for i, proxy in enumerate(self.proxies):
            proxy.close()
            (self.folder / f'proxy-{i}.txt').write_text(repr(proxy.events))
        for run in self.runs:
            run.close()

    def test_duplicates_and_old_generation(self):
        r = self.run_model('-p', '500', '-P', '500')
        with r.raw() as c:
            self.assertEqual(c.reply[0], WELCOME)
            c.socket.send(c.last)
            self.assertEqual(unpack(c.socket.recv(1200)), c.reply)
            state = c.call(ARRIVE, '1 0')
            c.socket.send(c.last)
            self.assertEqual(unpack(c.socket.recv(1200)), state)
            old = c.last
            self.assertEqual(c.call(ARRIVE, '1 0')[0], STATE)
            self.assertEqual(c.call(DETACH)[0], ACK)
            with r.raw() as replacement:
                self.assertEqual(replacement.reply[0], WELCOME)
                c.socket.send(old)
                self.assertEqual(replacement.call(PING)[0], STATE)
                self.assertEqual(replacement.call(DETACH)[0], ACK)
        r.stop(); r.check()
        self.assertEqual(r.text().count('Прибытие: авто #1 '), 1)
        self.assertEqual(r.text().count('Начало стоянки: авто #1 '), 1)

    def test_killed_car_and_terminal_result(self):
        r = self.run_model('-c', '2', '-p', '10', '-P', '10')
        car = r.car(1)
        until(lambda: 'Начало стоянки:' in r.text())
        car.kill(); r.wait(car, expected=-signal.SIGKILL)
        until(lambda: 'Окончание стоянки:' in r.text())
        # У UDP нет EOF; освобождение регистрации происходит по сроку активности.
        time.sleep(5.1)
        r.wait(r.car(1)); r.wait(r.car(2)); r.wait(r.server); r.check()
        self.assertEqual(r.text().count('Прибытие: авто #1 '), 1)

    def test_loss_duplicate_and_reorder(self):
        r = self.run_model('-p', '1000', '-P', '1000')
        proxy = self.proxy(r, chaos=True)
        car = r.spawn('parking_car', '127.0.0.1', proxy.port, '1')
        monitor = r.spawn('parking_monitor', '127.0.0.1', proxy.port, '--plain')
        until(lambda: 'Начало стоянки:' in r.text(), timeout=8)
        until(lambda: 'СОСТОЯНИЕ ПАРКОВКИ' in r.output(monitor), timeout=8)
        r.stop(); r.wait(car); r.wait(monitor); r.check()
        self.assertEqual(r.text().count('Прибытие:'), 1)
        self.assertTrue(any(event[1] == ARRIVE for event in proxy.events))

    def test_generator_with_loss(self):
        r = self.run_model('-c', '8', '-p', '10', '-P', '10')
        proxy = self.proxy(r, chaos=True)
        generator = r.spawn('parking_arrivals', '127.0.0.1', proxy.port)
        r.wait(generator); r.wait(r.server); r.check()
        self.assertEqual(r.text().count('Прибытие:'), 8)

    def test_lost_stop_and_ack(self):
        r = self.run_model('-p', '1000', '-P', '1000')
        proxy = self.proxy(r, chaos=True, stop_loss=3)
        monitor = r.spawn('parking_monitor', '127.0.0.1', proxy.port, '--plain')
        until(lambda: 'СОСТОЯНИЕ ПАРКОВКИ' in r.output(monitor), timeout=8)
        r.stop(); r.wait(monitor); r.check()
        self.assertIn('ИТОГОВАЯ СТАТИСТИКА', r.output(monitor))

    def test_total_link_loss_is_bounded(self):
        r = self.run_model('-p', '1000', '-P', '1000')
        proxy = self.proxy(r)
        car = r.spawn('parking_car', '127.0.0.1', proxy.port, '1')
        until(lambda: 'Начало стоянки:' in r.text())
        proxy.blackhole = True
        r.wait(car, expected=1)
        self.assertIsNone(r.server.poll())
        r.stop(); r.check()

    def test_stop_crosses_detach(self):
        r = self.run_model()
        proxy = self.proxy(r)
        monitor = r.spawn('parking_monitor', '127.0.0.1', proxy.port, '--plain')
        until(lambda: 'СОСТОЯНИЕ ПАРКОВКИ' in r.output(monitor))
        proxy.delay_detach = .2
        monitor.send_signal(signal.SIGINT)
        until(lambda: any(event[0] == 'request' and event[1] == DETACH for event in proxy.events))
        r.stop(); r.wait(monitor); r.check()
        self.assertTrue(any(event[0] == 'request' and event[1] == ACK for event in proxy.events))

    def test_large_and_slow_snapshots(self):
        r = self.run_model('-r', '2048', '-q', '4096', '-c', '2', '-p', '10', '-P', '10')
        with r.raw(3, 0) as slow:
            self.assertEqual(slow.call(SNAPSHOT, '0 0')[0], SNAPSHOT)
            monitor = r.monitor()
            until(lambda: '[ОБЫЧ 2048]' in r.output(monitor), timeout=10)
            r.wait(r.car(1)); r.wait(r.car(2)); r.wait(r.server); r.wait(monitor); r.check()

    def test_malformed_and_wrong_roles(self):
        r = self.run_model()
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            for data in (b'', b'x' * 39, b'x' * 1201, packet(HELLO, b'1\x001'),
                         packet(HELLO, '1 1')[:-1], packet(HELLO, '1 1') + b'x'):
                sock.sendto(data, ('127.0.0.1', int(r.port)))
        with r.raw(3, 0) as monitor:
            self.assertEqual(monitor.call(ARRIVE, '1 0')[0], ERROR)
            self.assertEqual(monitor.call(DETACH)[0], ACK)
        r.wait(r.car(1)); r.stop(); r.check()

    def test_server_epoch(self):
        r = self.run_model()
        with r.raw() as c:
            c.socket.send(packet(ARRIVE, '1 0', 2, c.server + 1, c.nonce, c.token))
            with self.assertRaises(socket.timeout):
                c.socket.recv(1200)
            self.assertNotIn('Прибытие:', r.text())
            self.assertEqual(c.call(ARRIVE, '1 0')[0], STATE)
            self.assertEqual(c.call(DETACH)[0], ACK)
        r.stop(); r.check()

    def test_stop_during_handshake(self):
        r = self.run_model()
        r.server.send_signal(signal.SIGTERM)
        # Отправка сигнала не доказывает, что сервер уже вошёл в финальную фазу.
        until(lambda: 'СИМУЛЯЦИЯ ПРЕРВАНА' in r.text())
        with r.raw() as c:
            self.assertEqual(c.reply[0], STOP)
            self.assertEqual(c.call(ACK)[0], ACK)
        r.wait(r.server); r.check()


# Повторно используем сценарии поведения, общие для TCP и UDP; TCP-специфичные тесты не импортируются.
for name in ('manual', 'generated', 'monitors_reconnect', 'observer_does_not_start_clock',
             'monitor_terminal', 'restart_parked_car', 'restart_queued_car', 'duplicate_active_car',
             'duplicate_generator', 'restart_generator', 'server_shutdown', 'server_crash',
             'short_limit_with_connecting_children', 'parallel_servers', 'busy_port_keeps_log',
             'repeated_seed', 'parameter_cases'):
    setattr(NetworkTests, 'test_' + name, getattr(previous.NetworkTests, 'test_' + name))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('bin', nargs='?', type=Path, default=BIN)
    parser.add_argument('--logs', type=Path, default=os.environ.get('PARKING_TEST_LOGS'))
    args, extra = parser.parse_known_args()
    BIN = args.bin.resolve(); previous.BIN = BIN
    LOGS = args.logs.resolve() if args.logs else Path(tempfile.mkdtemp(prefix='parking-udp-network-', dir='/tmp'))
    LOGS.mkdir(parents=True, exist_ok=True)
    print(f'Журналы UDP-проверок: {LOGS}', flush=True)
    unittest.main(argv=[__file__, *extra], verbosity=2)
