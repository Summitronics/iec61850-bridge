"""`iec61850d --capture-goose`: GOOSE frames on an interface to stdout as pcap.

Raw sockets need root, so the capture itself is tested only as root on a Linux host, on the
loopback interface. Nothing here runs against the Android build.
"""
import os
import select
import socket
import struct
import subprocess
import sys
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("IEC61850D_BIN", os.path.join(ROOT, "build", "host", "iec61850d"))
PUB = os.path.join(os.path.dirname(BIN), "iec61850-goose-pub")
ANDROID = bool(os.environ.get("IEC61850D_ADB_SERIAL"))
ROOTED = sys.platform.startswith("linux") and os.geteuid() == 0 and not ANDROID

DST = bytes.fromhex("010ccd010001")
SRC = bytes.fromhex("0250c2000001")


def goose(appid: int, payload: bytes = b"\x61\x03\x80\x01\x41") -> bytes:
    return struct.pack(">HHHH", appid, 8 + len(payload), 0, 0) + payload


def read_exactly(stream, n: int, timeout: float = 5.0) -> bytes:
    data = b""
    end = time.monotonic() + timeout
    while len(data) < n:
        left = end - time.monotonic()
        if left <= 0 or not select.select([stream], [], [], left)[0]:
            raise TimeoutError(f"got {len(data)} of {n} bytes")
        chunk = os.read(stream.fileno(), n - len(data))
        if not chunk:
            raise EOFError(f"got {len(data)} of {n} bytes")
        data += chunk
    return data


@unittest.skipUnless(ROOTED, "needs root on Linux")
class GooseCaptureTests(unittest.TestCase):
    def test_writes_goose_frames_as_pcap(self):
        p = subprocess.Popen([BIN, "--capture-goose", "lo", "--quiet"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        try:
            magic, major, minor, _, _, snaplen, linktype = struct.unpack("<IHHiIII", read_exactly(p.stdout, 24))
            self.assertEqual((magic, major, minor, snaplen, linktype), (0xA1B23C4D, 2, 4, 65535, 1))

            plain = DST + SRC + b"\x88\xb8" + goose(0x0001)
            tagged = DST + SRC + b"\x81\x00\x80\x0a" + b"\x88\xb8" + goose(0x0002)
            other = DST + SRC + b"\x08\x00" + bytes(46)
            with socket.socket(socket.AF_PACKET, socket.SOCK_RAW) as s:
                s.bind(("lo", 0))
                for frame in (other, plain, tagged):
                    s.send(frame)

            records = []
            for _ in range(2):
                sec, nsec, incl, orig = struct.unpack("<IIII", read_exactly(p.stdout, 16))
                self.assertEqual(incl, orig)
                self.assertLess(nsec, 1_000_000_000)
                self.assertLess(abs(sec - time.time()), 60)
                records.append(read_exactly(p.stdout, incl))
            self.assertEqual(records, [plain, tagged])
        finally:
            p.stdin.close()
            self.assertEqual(p.wait(timeout=5), 0)
            p.stdout.close()

    def test_captures_libiec61850s_publisher(self):
        p = subprocess.Popen([BIN, "--capture-goose", "lo", "--quiet"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        try:
            read_exactly(p.stdout, 24)
            subprocess.run([PUB, "lo"], check=True, timeout=10)
            for _ in range(8):
                incl = struct.unpack("<IIII", read_exactly(p.stdout, 16))[2]
                frame = read_exactly(p.stdout, incl)
                self.assertEqual(frame[:6], bytes.fromhex("010ccd010010"))
                tpid, tci, ethertype, appid = struct.unpack(">HHHH", frame[12:20])
                self.assertEqual((tpid, tci & 0xFFF, tci >> 13, ethertype, appid), (0x8100, 10, 4, 0x88B8, 0x3001))
                self.assertIn(b"E01_P1PROT/LLN0$GO$gcbTrip", frame)
        finally:
            p.stdin.close()
            self.assertEqual(p.wait(timeout=5), 0)
            p.stdout.close()

    def test_unknown_interface(self):
        p = subprocess.run([BIN, "--capture-goose", "nosuch0"], stdin=subprocess.DEVNULL, capture_output=True)
        self.assertEqual(p.returncode, 2)
        self.assertEqual(p.stdout, b"")


@unittest.skipIf(ANDROID, "runs the host build")
class GooseCaptureUsageTests(unittest.TestCase):
    @unittest.skipIf(ROOTED, "root may open raw sockets")
    def test_needs_root(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("Linux only")
        p = subprocess.run([BIN, "--capture-goose", "lo"], stdin=subprocess.DEVNULL, capture_output=True)
        self.assertEqual(p.returncode, 3)
        self.assertIn(b"root", p.stderr)

    def test_not_with_a_socket(self):
        p = subprocess.run([BIN, "--capture-goose", "lo", "--socket", "@x"], stdin=subprocess.DEVNULL, capture_output=True)
        self.assertEqual(p.returncode, 2)


if __name__ == "__main__":
    unittest.main()
