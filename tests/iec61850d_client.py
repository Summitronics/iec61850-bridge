"""Minimal iec61850d client for tests: spawns the daemon and speaks framed JSON-RPC 2.0.

With IEC61850D_ADB_SERIAL set, the daemon runs on that Android device or emulator through
`adb shell` (binary path on the device), and its abstract socket is reached via `adb forward`.
"""

import json
import os
import secrets
import socket
import struct
import subprocess
import tempfile
import threading
import queue

PROTOCOL_VERSION = "1.0.0"
ADB_SERIAL = os.environ.get("IEC61850D_ADB_SERIAL")
ADB = os.environ.get("ADB", "adb")
DEVICE_TMP = "/data/local/tmp"


class RpcError(Exception):
    def __init__(self, error):
        super().__init__(f"{error.get('code')}: {error.get('message')}")
        self.code = error.get("code")
        self.message = error.get("message")
        self.data = error.get("data")


class Daemon:
    """Runs iec61850d with a fresh token; stopping closes stdin, which makes it exit."""

    def __init__(self, binary, abstract=False, extra_args=()):
        self.token = secrets.token_hex(16)
        self.forward = None
        if ADB_SERIAL:
            abstract = True
            self.tmp = DEVICE_TMP
        else:
            self.tmp = tempfile.mkdtemp(prefix="iec61850d-test-")
        if abstract:
            self.socket_path = "@iec61850d-test-" + secrets.token_hex(4)
        else:
            self.socket_path = os.path.join(self.tmp, "d.sock")
        cmd = [binary, "--socket", self.socket_path, "--tmp-dir", self.tmp, *extra_args]
        if ADB_SERIAL:
            cmd = [ADB, "-s", ADB_SERIAL, "shell", *cmd]
        # stderr goes to a file: nobody reads a pipe, and a full pipe would block the daemon.
        self.stderr = tempfile.TemporaryFile()
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.stderr)
        self.proc.stdin.write((self.token + "\n").encode())
        self.proc.stdin.flush()
        line = self.proc.stdout.readline().decode().strip()
        if line != "READY":
            self.stop()
            raise RuntimeError(f"daemon did not become ready: {line!r}\n{self.log()}")
        self.address = self.socket_path
        if ADB_SERIAL:
            out = subprocess.check_output(
                [ADB, "-s", ADB_SERIAL, "forward", "tcp:0", "localabstract:" + self.socket_path[1:]], text=True)
            self.forward = int(out.strip())
            self.address = ("127.0.0.1", self.forward)

    def connect(self, hello=True, token=None):
        c = Client(self.address)
        if hello:
            c.hello(token or self.token)
        return c

    def log(self, tail=60):
        """The last lines the daemon wrote to stderr (sanitizer reports land here too)."""
        self.stderr.seek(0)
        return "\n".join(self.stderr.read().decode(errors="replace").splitlines()[-tail:])

    def stop(self, timeout=10):
        if self.proc.poll() is None:
            try:
                self.proc.stdin.close()
            except OSError:
                pass
            try:
                self.proc.wait(timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        for f in (self.proc.stdin, self.proc.stdout):
            try:
                f.close()
            except OSError:
                pass
        if self.forward:
            subprocess.run([ADB, "-s", ADB_SERIAL, "forward", "--remove", f"tcp:{self.forward}"],
                           capture_output=True)
            self.forward = None
        return self.proc.returncode


class Client:
    def __init__(self, address):
        if isinstance(address, tuple):
            self.sock = socket.create_connection(address)
        else:
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.connect("\0" + address[1:] if address.startswith("@") else address)
        self.next_id = 1
        self.responses = {}
        self.notifications = queue.Queue()
        self.cond = threading.Condition()
        self.closed = False
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise EOFError
            buf += chunk
        return buf

    def _read_loop(self):
        try:
            while True:
                (length,) = struct.unpack(">I", self._recv_exact(4))
                msg = json.loads(self._recv_exact(length))
                if "id" in msg and ("result" in msg or "error" in msg):
                    with self.cond:
                        self.responses[msg["id"]] = msg
                        self.cond.notify_all()
                else:
                    self.notifications.put(msg)
        except (EOFError, OSError):
            pass
        with self.cond:
            self.closed = True
            self.cond.notify_all()

    def send_raw(self, payload: bytes):
        self.sock.sendall(struct.pack(">I", len(payload)) + payload)

    def call(self, method, params=None, timeout=30):
        with self.cond:
            rid = self.next_id
            self.next_id += 1
        msg = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(json.dumps(msg).encode())
        with self.cond:
            if not self.cond.wait_for(lambda: rid in self.responses or self.closed, timeout):
                raise TimeoutError(method)
            if rid not in self.responses:
                raise EOFError(f"connection closed during {method}")
            resp = self.responses.pop(rid)
        if "error" in resp:
            raise RpcError(resp["error"])
        return resp["result"]

    def hello(self, token):
        return self.call("protocol.hello", {"token": token, "protocolVersion": PROTOCOL_VERSION,
                                            "client": "tests"})

    def wait_notification(self, method, timeout=10, predicate=None):
        import time
        deadline = time.monotonic() + timeout
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError(method)
            try:
                n = self.notifications.get(timeout=left)
            except queue.Empty:
                raise TimeoutError(method)
            if n.get("method") == method and (predicate is None or predicate(n.get("params", {}))):
                return n["params"]

    def wait_closed(self, timeout=5):
        with self.cond:
            return self.cond.wait_for(lambda: self.closed, timeout)

    def close(self):
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()
