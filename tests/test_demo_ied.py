"""Tests for iec61850-demo-ied, exercised through iec61850d like the app does.

Environment:
  IEC61850_DEMO_IED_BIN  demo IED binary (default: build/host/iec61850-demo-ied, or
                         /data/local/tmp/iec61850-demo-ied on a device)
  IEC61850D_BIN, IEC61850D_ADB_SERIAL  as in test_integration.py; on a device both processes
                         run there and talk over its loopback, as in the app
"""

import base64
import os
import shutil
import socket
import subprocess
import tempfile
import time
import unittest

from iec61850d_client import ADB, ADB_SERIAL, Daemon, RpcError

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DAEMON = os.environ.get("IEC61850D_BIN", os.path.join(ROOT, "build", "host", "iec61850d"))
DEMO = os.environ.get("IEC61850_DEMO_IED_BIN",
                      "/data/local/tmp/iec61850-demo-ied" if ADB_SERIAL
                      else os.path.join(ROOT, "build", "host", "iec61850-demo-ied"))
ON, OFF, MOVING = "10", "01", "00"


def free_port():
    if ADB_SERIAL:
        return 10112
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class DemoIed:
    """Runs the demo IED; it exits when its stdin closes."""

    def __init__(self, *args):
        self.port = free_port()
        cmd = [DEMO, "--port", str(self.port), *args]
        if ADB_SERIAL:
            cmd = [ADB, "-s", ADB_SERIAL, "shell", *cmd]
        self.stderr = tempfile.TemporaryFile()
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.stderr)
        line = self.proc.stdout.readline().decode().strip()
        if line != "READY":
            self.stop()
            raise RuntimeError(f"demo IED did not become ready: {line!r}\n{self.log()}")

    def log(self):
        self.stderr.seek(0)
        return self.stderr.read().decode(errors="replace")

    def stop(self, timeout=10):
        if self.proc.poll() is None:
            self.proc.stdin.close()
            try:
                self.proc.wait(timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        return self.proc.returncode


class DemoIedTests(unittest.TestCase):
    ARGS = ()

    def setUp(self):
        self.ied = DemoIed(*self.ARGS)
        self.daemon = Daemon(DAEMON)
        self.client = self.daemon.connect()
        r = self.call("associate", host="127.0.0.1", port=self.ied.port)
        self.identity = r["identity"]
        self.aid = r["association"]

    def tearDown(self):
        self.client.close()
        self.assertEqual(self.daemon.stop(), 0, self.daemon.log())
        self.assertEqual(self.ied.stop(), 0, self.ied.log())

    def call(self, method, **params):
        return self.client.call(method, params)

    def read(self, reference, fc):
        r = self.call("getDataValues", association=self.aid, items=[{"reference": reference, "fc": fc}])
        return r["results"][0]["value"]["value"]

    def wait_for(self, reference, fc, expected, timeout=8):
        deadline = time.monotonic() + timeout
        while (value := self.read(reference, fc)) != expected and time.monotonic() < deadline:
            time.sleep(0.1)
        self.assertEqual(value, expected, reference)

    def operate(self, obj, value, method="operate"):
        return self.call(method, association=self.aid, object=obj, ctlVal={"type": "boolean", "value": value})

    def test_identity_and_model(self):
        self.assertEqual((self.identity["vendor"], self.identity["model"]), ("Summitronics", "Demo IED"))
        self.assertEqual(self.call("getServerDirectory", association=self.aid)["logicalDevices"],
                         ["DemoCtrl", "DemoMeas", "DemoProt"])
        self.assertEqual(self.read("DemoCtrl/XCBR1.Pos.stVal", "ST"), ON)
        self.assertEqual(self.read("DemoProt/PTOC1.StrVal.setMag.f", "SP"), 800)

    def test_measurements_follow_the_load(self):
        first = self.read("DemoMeas/MMXU1.TotW.mag.f", "MX")
        self.assertGreater(first, 4e6)
        self.assertAlmostEqual(self.read("DemoMeas/MMXU1.Hz.mag.f", "MX"), 50.0, delta=0.05)
        time.sleep(0.5)
        self.assertNotEqual(self.read("DemoMeas/MMXU1.TotW.mag.f", "MX"), first)

    def test_breaker_select_before_operate(self):
        r = self.call("select", association=self.aid, object="DemoCtrl/CSWI1.Pos")
        self.assertEqual(r["controlModel"], "sbo-with-normal-security")
        self.operate("DemoCtrl/CSWI1.Pos", False)
        self.wait_for("DemoCtrl/XCBR1.Pos.stVal", "ST", OFF)
        self.wait_for("DemoMeas/MMXU1.TotW.mag.f", "MX", 0)
        self.assertEqual(self.read("DemoCtrl/XCBR1.OpCnt.stVal", "ST"), 1)

    def test_disconnector_interlocked_by_breaker(self):
        with self.assertRaises(RpcError) as cm:
            self.operate("DemoCtrl/CSWI2.Pos", False)
        self.assertEqual(cm.exception.data["lastApplError"]["addCause"], 10)  # blocked-by-interlocking
        self.call("select", association=self.aid, object="DemoCtrl/CSWI1.Pos")
        self.operate("DemoCtrl/CSWI1.Pos", False)
        self.wait_for("DemoCtrl/XCBR1.Pos.stVal", "ST", OFF)
        r = self.operate("DemoCtrl/CSWI2.Pos", False)
        self.assertEqual(r["controlModel"], "direct-with-enhanced-security")
        self.wait_for("DemoCtrl/XSWI1.Pos.stVal", "ST", MOVING, timeout=1.5)
        n = self.client.wait_notification("commandTermination", timeout=10)
        self.assertTrue(n["success"])
        self.assertEqual(self.read("DemoCtrl/XSWI1.Pos.stVal", "ST"), OFF)

    def test_lamp_test(self):
        self.operate("DemoCtrl/GGIO1.SPCSO1", True)
        self.assertTrue(self.read("DemoCtrl/GGIO1.Ind1.stVal", "ST"))

    def test_overcurrent_trip(self):
        r = self.call("setDataValues", association=self.aid, items=[
            {"reference": "DemoProt/PTOC1.StrVal.setMag.f", "fc": "SP", "value": {"type": "float", "value": 5}}])
        self.assertIn("error", r["results"][0])
        r = self.call("setDataValues", association=self.aid, items=[
            {"reference": "DemoProt/PTOC1.StrVal.setMag.f", "fc": "SP", "value": {"type": "float", "value": 100}}])
        self.assertEqual(r["results"], [{}])
        self.wait_for("DemoProt/PTRC1.Tr.general", "ST", True)
        self.wait_for("DemoCtrl/XCBR1.Pos.stVal", "ST", OFF)
        self.wait_for("DemoProt/PTRC1.Tr.general", "ST", False)

    def test_interlocking_nodes(self):
        self.assertEqual(self.read("DemoCtrl/CILO1.EnaOpn.stVal", "ST"), True)
        self.assertEqual(self.read("DemoCtrl/CILO2.EnaOpn.stVal", "ST"), False)
        self.assertEqual(self.read("DemoCtrl/CILO2.EnaCls.stVal", "ST"), False)
        self.call("select", association=self.aid, object="DemoCtrl/CSWI1.Pos")
        self.operate("DemoCtrl/CSWI1.Pos", False)
        self.wait_for("DemoCtrl/CILO2.EnaOpn.stVal", "ST", True)
        self.operate("DemoCtrl/CSWI2.Pos", False)
        self.wait_for("DemoCtrl/CILO1.EnaCls.stVal", "ST", False, timeout=1.5)
        # A refused select with normal security is a failed read of SBO, so it carries no cause.
        with self.assertRaises(RpcError):
            self.call("select", association=self.aid, object="DemoCtrl/CSWI1.Pos")
        self.wait_for("DemoCtrl/CILO1.EnaCls.stVal", "ST", True)

    def test_setting_groups(self):
        sgcb, start = "DemoProt/LLN0.SGCB", "DemoProt/PTOC2.StrVal.setMag.f"
        sg = self.call("getSGCBValues", association=self.aid, sgcb=sgcb)
        self.assertEqual((sg["numOfSG"], sg["actSG"]), (2, 1))
        self.assertEqual(self.read(start, "SG"), 1500)
        self.call("selectActiveSG", association=self.aid, sgcb=sgcb, settingGroup=2)
        self.assertEqual(self.read(start, "SG"), 600)
        self.assertEqual(self.read("DemoProt/PTOC2.OpDlTmms.setVal", "SG"), 0)

        self.call("selectEditSG", association=self.aid, sgcb=sgcb, settingGroup=1)
        self.assertEqual(self.call("getEditSGValue", association=self.aid, items=[{"reference": start}])
                         ["results"][0]["value"]["value"], 1500)
        r = self.call("setEditSGValue", association=self.aid,
                      items=[{"reference": start, "value": {"type": "float", "value": 20}}])
        self.assertIn("error", r["results"][0])
        r = self.call("setEditSGValue", association=self.aid,
                      items=[{"reference": start, "value": {"type": "float", "value": 1400}}])
        self.assertEqual(r["results"], [{}])
        self.call("confirmEditSGValues", association=self.aid, sgcb=sgcb)
        self.assertEqual(self.read(start, "SG"), 600)
        self.call("selectActiveSG", association=self.aid, sgcb=sgcb, settingGroup=1)
        self.assertEqual(self.read(start, "SG"), 1400)

    def test_no_file_service_without_a_directory(self):
        with self.assertRaises(RpcError):
            self.call("getFileDirectory", association=self.aid)

    def test_position_report(self):
        rcb = "DemoCtrl/LLN0.PositionsRCB01"
        self.call("setURCBValues", association=self.aid, rcb=rcb, values={
            "trgOps": ["dataChange"], "optFlds": ["dataReference", "reasonForInclusion"], "rptEna": True})
        self.call("select", association=self.aid, object="DemoCtrl/CSWI1.Pos")
        self.operate("DemoCtrl/CSWI1.Pos", False)
        n = self.client.wait_notification(
            "report", timeout=10, predicate=lambda n: any("dataChange" in v.get("reasons", ()) for v in n["values"]))
        changed = [v for v in n["values"] if "dataChange" in v.get("reasons", ())]
        self.assertEqual(changed[0]["reference"], "DemoCtrl/XCBR1.Pos")


class DemoIedFileTests(DemoIedTests):
    """The demo IED with --files: the tests above still pass, and these use the file service."""

    def setUp(self):
        if ADB_SERIAL:
            self.files = "/data/local/tmp/iec61850-demo-files"
            subprocess.run([ADB, "-s", ADB_SERIAL, "shell", "rm", "-rf", self.files], check=True)
        else:
            self.files = tempfile.mkdtemp()
            self.addCleanup(shutil.rmtree, self.files)
        self.ARGS = ("--files", self.files)
        super().setUp()

    def names(self, directory):
        return [e["name"] for e in self.call("getFileDirectory", association=self.aid, directory=directory)["entries"]]

    def get(self, name):
        return base64.b64decode(self.call("getFile", association=self.aid, file=name)["data"])

    def test_no_file_service_without_a_directory(self):
        self.assertIn("events.log", " ".join(self.names("LOG")))

    def test_sample_record(self):
        names = self.names("COMTRADE")
        cfg = next(n for n in names if n.endswith(".cfg"))
        self.assertIn(cfg[:-4] + ".dat", names)
        lines = self.get(cfg if "/" in cfg else "COMTRADE/" + cfg).decode().splitlines()
        self.assertEqual(lines[0], "Demo,DemoProt,1999")
        self.assertEqual(lines[1], "6,6A,0D")
        self.assertEqual(lines[-2:], ["ASCII", "1"])

    def test_trip_writes_a_record_and_logs_it(self):
        before = len(self.names("COMTRADE"))
        self.call("setDataValues", association=self.aid, items=[
            {"reference": "DemoProt/PTOC1.StrVal.setMag.f", "fc": "SP", "value": {"type": "float", "value": 100}}])
        self.wait_for("DemoCtrl/XCBR1.Pos.stVal", "ST", OFF)
        deadline = time.monotonic() + 5
        while len(self.names("COMTRADE")) < before + 2 and time.monotonic() < deadline:
            time.sleep(0.1)
        self.assertEqual(len(self.names("COMTRADE")), before + 2)
        log = self.get("LOG/events.log").decode()
        self.assertIn("PTOC1 operated", log)
        self.assertIn("breaker open", log)

    def test_upload_and_delete(self):
        payload = os.urandom(2000)
        self.call("setFile", association=self.aid, file="upload.bin", data=base64.b64encode(payload).decode())
        self.assertEqual(self.get("upload.bin"), payload)
        self.call("deleteFile", association=self.aid, file="upload.bin")
        self.assertNotIn("upload.bin", [e["name"] for e in self.call("getFileDirectory", association=self.aid)["entries"]])


if __name__ == "__main__":
    unittest.main()
