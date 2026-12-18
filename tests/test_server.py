"""Run with python3 tests/test_server.py /path/to/client (100x clock)."""

import subprocess
import sys
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from queue import Empty, Queue
from threading import Event, Thread
from time import monotonic


STREAM = "/api/v1/stream?region=RU-BEL,RU-KRS"
ACTIVE = "/api/v1/active?region=RU-BEL,RU-KRS"
AGENT = "errata-alerts-esp32/1.0.0 (+https://github.com/ikorfale/errata-alerts-esp32) test-probe"
SNAPSHOT = '{"active":[{"region":"RU-BEL","state":"uav"}]}'
STATE = f"event: state\r\ndata: {SNAPSHOT}\r\n\r\n"


class Request(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        # The test thread controls exactly when each response starts and ends.
        self.arrived = monotonic()
        self.done = Event()
        self.server.requests.put(self)
        self.done.wait(10)

    def stream(self, events):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Connection", "close")
        self.end_headers()
        self.write(events)

    def write(self, events):
        self.wfile.write(events.encode())

    def reply(self, status, body="", etag=None):
        self.send_response(status)
        self.send_header("Connection", "close")
        self.send_header("Content-Type", "application/json")
        if status != 304:
            self.send_header("Content-Length", str(len(body.encode())))
        if etag:
            self.send_header("ETag", etag)
        self.end_headers()
        self.write(body)
        self.done.set()


class ClientTest(unittest.TestCase):
    def setUp(self):
        server = ThreadingHTTPServer(("127.0.0.1", 0), Request)
        self.requests = server.requests = Queue()
        Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)

        client = subprocess.Popen([CLIENT, str(server.server_port)], text=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.addCleanup(client.stdout.close)
        self.addCleanup(client.wait)
        self.addCleanup(client.kill)
        self.lines = Queue()
        self.errors = []

        def read_output():
            for line in client.stdout:
                self.lines.put(line.rstrip())
            self.lines.put("<client exited>")

        Thread(target=read_output, daemon=True).start()

    def expect(self, expected):
        deadline = monotonic() + 2
        while True:
            try:
                line = self.lines.get(timeout=max(0, deadline - monotonic()))
            except Empty:
                self.fail(f"Waiting for {expected!r}, errors: {self.errors}")
            if not line.startswith("error "):
                self.assertEqual(line, expected)
                return
            self.errors.append(line)

    def request(self, path=None):
        try:
            req = self.requests.get(timeout=2)
        except Empty:
            self.fail(f"Waiting for {path or 'a request'}, errors: {self.errors}")
        self.addCleanup(req.done.set)
        if path:
            self.assertEqual(req.path, path)
        self.assertEqual(req.headers["User-Agent"], AGENT)
        return req

    def keep_alive(self, stream):
        # Four 20-second intervals span more than the 60-second idle limit.
        for _ in range(4):
            with self.assertRaises(Empty):
                self.requests.get(timeout=0.2)
            stream.write(": keepalive\n\n")

    def test_snapshot_change_and_resume(self):
        stream = self.request(STREAM)
        self.assertIsNone(stream.headers["Last-Event-ID"])
        stream.stream("retry: 27000\r\n\r\n" + STATE +
                      "id: 1371\nevent: change\n"
                      'data: {"region":"RU-BEL","from":"uav",\n'
                      'data: "to":"missile","n":1371}\n\n')
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.expect("change RU-BEL uav -> missile")
        closed = monotonic()
        stream.done.set()
        resumed = self.request(STREAM)
        self.assertGreaterEqual(resumed.arrived - closed, 0.24)
        self.assertEqual(resumed.headers["Last-Event-ID"], "1371")
        resumed.stream('event: state\ndata: {"active":[]}\n\n')
        self.expect("state RU-BEL=clear RU-KRS=clear")

    def test_keepalives_then_silence(self):
        stream = self.request(STREAM)
        stream.stream(STATE)
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.keep_alive(stream)
        silent = monotonic()
        poll = self.request(ACTIVE)
        self.assertGreaterEqual(poll.arrived - silent, 0.54)
        poll.reply(200, SNAPSHOT)
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.assertTrue(self.errors)
        self.request(STREAM)

    def test_replay_does_not_replace_newer_snapshot(self):
        initial = self.request(STREAM)
        initial.stream(STATE + 'id: 3\nevent: change\ndata: {"region":"RU-BEL","to":"clear"}\n\n')
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.expect("change RU-BEL uav -> clear")
        initial.done.set()
        resumed = self.request(STREAM)
        self.assertEqual(resumed.headers["Last-Event-ID"], "3")
        resumed.stream(
            'event: state\ndata: {"updated":"2026-12-18T12:00:00.000Z",'
            '"active":[{"region":"RU-BEL","state":"missile"}]}\n\n'
            'id: 4\nevent: change\ndata: {"at":"2026-12-18T11:58:00.000Z",'
            '"region":"RU-BEL","from":"clear","to":"uav"}\n\n'
            'id: 5\nevent: change\ndata: {"at":"2026-12-18T12:01:00.000Z",'
            '"region":"RU-BEL","to":"clear"}\n\n')
        self.expect("state RU-BEL=missile RU-KRS=clear")
        self.expect("change RU-BEL clear -> uav")
        self.expect("change RU-BEL missile -> clear")

    def test_chunked_stream_and_interrupted_event(self):
        req = self.request(STREAM)
        req.send_response(200)
        req.send_header("Content-Type", "text/event-stream")
        req.send_header("Transfer-Encoding", "chunked")
        req.end_headers()
        events = (STATE + 'event: notice\ndata: {"type":"resume_gap"}\n\n'
                  'id: 17\nevent: change\ndata: {"region":"RU-BEL","to":"clear"}\n\n'
                  'id: 18\nevent: change\ndata: {"region":"RU-BEL","to":"uav"}\n')
        for start in range(0, len(events), 7):
            chunk = events[start:start + 7]
            req.write(f"{len(chunk):x};ext=test\r\n{chunk}\r\n")
        req.write("0\r\n\r\n")
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.expect("notice resume_gap")
        self.expect("change RU-BEL uav -> clear")
        # The final record never reached a blank line and must be replayed.
        self.assertEqual(self.request(STREAM).headers["Last-Event-ID"], "17")

    def test_bad_snapshot_does_not_clear_an_alert(self):
        self.request(STREAM).stream(
            STATE + 'event: state\ndata: {"active":[{"region":"RU-BEL"}]}\n\n')
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.request(ACTIVE).reply(503)
        self.request(STREAM).stream(
            'event: change\ndata: {"region":"RU-BEL","to":"missile"}\n\n')
        self.expect("change RU-BEL uav -> missile")
        self.assertIn("error invalid SSE record", self.errors)

    def test_503_fallback_and_recovery(self):
        self.request(STREAM).reply(503)
        first = self.request(ACTIVE)
        self.assertIsNone(first.headers["If-None-Match"])
        first.reply(200, '{"active":[{"region":"RU-KRS","state":"uav+missile"}]}',
                    etag='W/"abc"')
        self.expect("state RU-BEL=clear RU-KRS=uav+missile")
        self.assertTrue(self.errors)

        for _ in range(12):
            req = self.request()
            if req.path == ACTIVE:
                break
            self.assertEqual(req.path, STREAM)
            req.reply(503)
        else:
            self.fail("No second poll while streams were unavailable")
        self.assertGreaterEqual(req.arrived - first.arrived, 0.56)
        self.assertEqual(req.headers["If-None-Match"], 'W/"abc"')
        req.reply(304)
        self.expect("state RU-BEL=clear RU-KRS=uav+missile")
        stream = self.request(STREAM)
        stream.stream('event: state\ndata: {"active":[]}\n\n')
        self.expect("state RU-BEL=clear RU-KRS=clear")
        self.keep_alive(stream)

    def test_corrections(self):
        self.request(STREAM).stream(
            STATE +
            'id: 41\nevent: retraction\ndata: {"region":"RU-BEL","to":"clear"}\n\n'
            'id: 42\nevent: provisional_cleared\ndata: {"region":"RU-BEL"}\n\n')
        self.expect("state RU-BEL=uav RU-KRS=clear")
        self.expect("change RU-BEL uav -> clear")
        region = self.request("/api/v1/region/RU-BEL?fields=state")
        region.reply(200, '{"region":"RU-BEL","state":"missile"}')
        self.expect("change RU-BEL clear -> missile")
        self.assertEqual(self.request(STREAM).headers["Last-Event-ID"], "42")


if __name__ == "__main__":
    CLIENT = sys.argv.pop(1)
    unittest.main()
