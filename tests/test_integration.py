"""Integration tests for iec61850d against the IED simulator (tools/ied-sim).

Environment:
  IEC61850D_BIN       daemon binary (default: build/host/iec61850d)
  IEC61850D_SIM_HOST  simulator host (default: 127.0.0.1); ports as in tools/ied-sim/entrypoint.sh
  IEC61850D_TEST_PKI  output of tools/ied-sim/gen-test-pki.sh shared with the simulator
                      (default: build/test-pki); TLS tests are skipped without it
  IEC61850D_ADB_SERIAL  run the daemon on this device/emulator; IEC61850D_BIN is then the path on
                      the device and IEC61850D_SIM_HOST defaults to 10.0.2.2 (the emulator's host)

Run: python3 -m unittest discover -s tests -v
"""

import base64
import json
import os
import socket
import struct
import subprocess
import threading
import time
import unittest

from iec61850d_client import ADB, ADB_SERIAL, Daemon, RpcError

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("IEC61850D_BIN", os.path.join(ROOT, "build", "host", "iec61850d"))
# Address of the simulator as the daemon sees it, and of this test process as the daemon sees it.
SIM = os.environ.get("IEC61850D_SIM_HOST", "10.0.2.2" if ADB_SERIAL else "127.0.0.1")
TEST_HOST = "10.0.2.2" if ADB_SERIAL else "127.0.0.1"
SIM_LOCAL = "127.0.0.1" if ADB_SERIAL else SIM
local_only = unittest.skipIf(ADB_SERIAL, "inspects the local daemon process")
# https://semver.org/#is-there-a-suggested-regular-expression-regex-to-check-a-semver-string
SEMVER = (r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)"
          r"(?:-((?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*)(?:\.(?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*))*))?"
          r"(?:\+([0-9a-zA-Z-]+(?:\.[0-9a-zA-Z-]+)*))?$")


def assert_clean_exit(test, daemon):
    rc = daemon.stop()
    test.assertEqual(rc, 0, f"daemon exited with {rc}; its stderr:\n{daemon.log()}")


def daemon_cmd(*args):
    return [ADB, "-s", ADB_SERIAL, "shell", BIN, *args] if ADB_SERIAL else [BIN, *args]
PKI = os.environ.get("IEC61850D_TEST_PKI", os.path.join(ROOT, "build", "test-pki"))

PORT_BASIC_IO = 10102
PORT_CONTROL = 10103
PORT_SG = 10104
PORT_FILES = 10105
PORT_PASSWORD = 10106
PORT_TLS = 3782

LD = "simpleIOGenericIO"


def read(path):
    with open(path) as f:
        return f.read()


class TcpProxy:
    """Forwards one port to the simulator so a test can cut the connection under the daemon."""

    def __init__(self, port):
        self.target = (SIM_LOCAL, port)
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.socks = []
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        try:
            client, _ = self.listener.accept()
        except OSError:
            return
        server = socket.create_connection(self.target)
        self.socks += [client, server]
        for a, b in ((client, server), (server, client)):
            threading.Thread(target=self._pump, args=(a, b), daemon=True).start()

    @staticmethod
    def _pump(src, dst):
        try:
            while data := src.recv(65536):
                dst.sendall(data)
        except OSError:
            pass

    def cut(self):
        for s in self.socks + [self.listener]:
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            s.close()


class DaemonTestCase(unittest.TestCase):
    def setUp(self):
        self.daemon = Daemon(BIN)
        self.client = self.daemon.connect()

    def tearDown(self):
        self.client.close()
        assert_clean_exit(self, self.daemon)

    def call(self, method, **params):
        return self.client.call(method, params)

    def associate(self, port, **extra):
        return self.call("associate", host=SIM, port=port, **extra)["association"]


class ProtocolTests(unittest.TestCase):
    def test_version_flag(self):
        out = subprocess.run(daemon_cmd("--version"), capture_output=True, text=True, check=True).stdout
        self.assertIn("protocol 1.1.0", out)
        self.assertRegex(out.split()[1], SEMVER)
        self.assertIn("libiec61850 1.6.3", out)

    def test_rejects_short_token(self):
        p = subprocess.run(daemon_cmd("--socket", "@iec61850d-short"), input="short\n", capture_output=True, text=True)
        self.assertEqual(p.returncode, 2)

    def test_handshake(self):
        d = Daemon(BIN)
        try:
            c = d.connect(hello=False)
            r = c.hello(d.token)
            self.assertEqual(r["protocolVersion"], "1.1.0")
            self.assertRegex(r["version"], SEMVER)
            self.assertIn("libiec61850", r["libraries"])
            self.assertIn("tls", r["features"])
            # Android network handles exist on Android only; an unknown one fails the connect there.
            if ADB_SERIAL:
                self.assertIn("network", r["features"])
                with self.assertRaises(RpcError) as cm:
                    c.call("associate", {"host": SIM, "port": PORT_BASIC_IO, "connectTimeout": 2000, "network": 4294967309})
                self.assertNotEqual(cm.exception.code, -32602)
            else:
                self.assertNotIn("network", r["features"])
                with self.assertRaises(RpcError) as cm:
                    c.call("associate", {"host": "127.0.0.1", "network": 4294967309})
                self.assertEqual(cm.exception.code, -32602)
            with self.assertRaises(RpcError) as cm:
                c.call("associate", {"host": "127.0.0.1", "network": "wlan0"})
            self.assertEqual(cm.exception.code, -32602)
            with self.assertRaises(RpcError) as cm:
                c.hello(d.token)
            self.assertEqual(cm.exception.code, -32600)
            c.close()
        finally:
            assert_clean_exit(self, d)

    def test_bad_token_closes_connection(self):
        d = Daemon(BIN)
        try:
            c = d.connect(hello=False)
            with self.assertRaises(RpcError) as cm:
                c.hello("0" * 32)
            self.assertEqual(cm.exception.code, -32001)
            self.assertTrue(c.wait_closed())
        finally:
            d.stop()

    def test_request_before_hello(self):
        d = Daemon(BIN)
        try:
            c = d.connect(hello=False)
            with self.assertRaises(RpcError) as cm:
                c.call("getServerDirectory", {"association": "a1"})
            self.assertEqual(cm.exception.code, -32001)
            self.assertTrue(c.wait_closed())
        finally:
            d.stop()

    def test_version_mismatch(self):
        d = Daemon(BIN)
        try:
            c = d.connect(hello=False)
            with self.assertRaises(RpcError) as cm:
                c.call("protocol.hello", {"token": d.token, "protocolVersion": "2.0.0"})
            self.assertEqual(cm.exception.code, -32003)
        finally:
            d.stop()

    def test_malformed_requests(self):
        d = Daemon(BIN)
        try:
            c = d.connect()
            with self.assertRaises(RpcError) as cm:
                c.call("noSuchMethod", {"association": "a1"})
            self.assertEqual(cm.exception.code, -32601)
            with self.assertRaises(RpcError) as cm:
                c.call("getServerDirectory", {"association": "a99"})
            self.assertEqual(cm.exception.code, -32002)
            with self.assertRaises(RpcError) as cm:
                c.call("getServerDirectory", [1, 2])
            self.assertEqual(cm.exception.code, -32602)
            c.send_raw(b"{not json")
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and None not in c.responses:
                time.sleep(0.05)
            self.assertEqual(c.responses[None]["error"]["code"], -32700)
            # still usable afterwards
            self.assertEqual(c.call("listAssociations"), {"associations": []})
            c.close()
        finally:
            assert_clean_exit(self, d)

    def test_oversized_frame_closes_connection(self):
        d = Daemon(BIN)
        try:
            c = d.connect()
            c.sock.sendall(struct.pack(">I", 0x7FFFFFFF))
            self.assertTrue(c.wait_closed())
            c2 = d.connect()
            self.assertEqual(c2.call("listAssociations"), {"associations": []})
            c2.close()
        finally:
            assert_clean_exit(self, d)

    def test_client_limit(self):
        d = Daemon(BIN)
        try:
            clients = [d.connect() for _ in range(4)]
            extra = d.connect(hello=False)
            self.assertTrue(extra.wait_closed())
            self.assertEqual(extra.responses[None]["error"]["code"], -32004)
            clients.pop().close()
            time.sleep(0.2)
            clients.append(d.connect())
            for c in clients:
                c.close()
        finally:
            assert_clean_exit(self, d)

    @local_only
    def test_exits_when_stdin_closes(self):
        d = Daemon(BIN)
        path = d.socket_path
        self.assertTrue(os.path.exists(path))
        assert_clean_exit(self, d)
        self.assertFalse(os.path.exists(path))

    def test_abstract_socket_and_shutdown(self):
        d = Daemon(BIN, abstract=True)
        c = d.connect()
        c.call("daemon.shutdown")
        self.assertEqual(d.proc.wait(10), 0)

    @local_only
    def test_sigterm(self):
        d = Daemon(BIN)
        d.proc.terminate()
        self.assertEqual(d.proc.wait(10), 0)


class AssociationTests(DaemonTestCase):
    def test_associate_and_release(self):
        r = self.call("associate", host=SIM, port=PORT_BASIC_IO)
        self.assertEqual(r["identity"]["model"], "basic io")
        aid = r["association"]
        listed = self.call("listAssociations")["associations"]
        self.assertEqual([x["association"] for x in listed], [aid])
        self.assertEqual(listed[0]["state"], "connected")
        self.call("release", association=aid)
        deadline = time.monotonic() + 5
        while self.call("listAssociations")["associations"] and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertEqual(self.call("listAssociations")["associations"], [])
        with self.assertRaises(RpcError) as cm:
            self.call("getServerDirectory", association=aid)
        self.assertEqual(cm.exception.code, -32002)

    def test_abort(self):
        aid = self.associate(PORT_BASIC_IO)
        self.call("abort", association=aid)

    def test_connection_refused(self):
        with self.assertRaises(RpcError) as cm:
            self.call("associate", host="127.0.0.1", port=1, connectTimeout=2000)
        self.assertIn(cm.exception.code, (100, 101, 102, 103))
        self.assertEqual(self.call("listAssociations")["associations"], [])

    def test_parallel_associations(self):
        ids = [self.associate(p) for p in (PORT_BASIC_IO, PORT_CONTROL, PORT_SG, PORT_FILES)]
        self.assertEqual(len(set(ids)), 4)
        results = {}

        def browse(aid):
            results[aid] = self.client.call("getServerDirectory", {"association": aid})

        threads = [threading.Thread(target=browse, args=(a,)) for a in ids]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        self.assertEqual(results[ids[2]]["logicalDevices"], ["DEMOPROT"])

    def test_connection_lost(self):
        proxy = TcpProxy(PORT_BASIC_IO)
        aid = self.call("associate", host=TEST_HOST, port=proxy.port)["association"]
        proxy.cut()
        n = self.client.wait_notification("connectionLost", timeout=15)
        self.assertEqual(n["association"], aid)
        deadline = time.monotonic() + 5
        while self.call("listAssociations")["associations"] and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertEqual(self.call("listAssociations")["associations"], [])

    def test_password_authentication(self):
        with self.assertRaises(RpcError) as cm:
            self.call("associate", host=SIM, port=PORT_PASSWORD, password="wrong")
        self.assertIn(cm.exception.code, (100, 102))
        aid = self.associate(PORT_PASSWORD, password="user1@testpw")
        self.assertEqual(self.call("getServerDirectory", association=aid)["logicalDevices"], [LD])

    @unittest.skipUnless(os.path.exists(os.path.join(PKI, "root_CA1.pem")), "no test PKI")
    def test_tls(self):
        tls = {
            "caCertificates": [read(os.path.join(PKI, "root_CA1.pem"))],
            "certificate": read(os.path.join(PKI, "client_CA1_1.pem")),
            "privateKey": read(os.path.join(PKI, "client_CA1_1.key")),
        }
        r = self.call("associate", host=SIM, port=PORT_TLS, tls=tls)
        self.assertTrue(r["tls"])
        self.assertTrue(self.call("getServerDirectory", association=r["association"])["logicalDevices"])

    @unittest.skipUnless(os.path.exists(os.path.join(PKI, "root_CA1.pem")), "no test PKI")
    def test_tls_rejects_unknown_server(self):
        tls = {
            "caCertificates": [read(os.path.join(PKI, "client_CA1_2.pem"))],
            "certificate": read(os.path.join(PKI, "client_CA1_1.pem")),
            "privateKey": read(os.path.join(PKI, "client_CA1_1.key")),
        }
        with self.assertRaises(RpcError) as cm:
            self.call("associate", host=SIM, port=PORT_TLS, tls=tls, connectTimeout=3000)
        self.assertIn(cm.exception.code, (100, 102, 103))
        with self.assertRaises(RpcError) as cm:
            self.call("associate", host=SIM, port=PORT_TLS, tls={"certificate": "not a pem"})
        self.assertEqual(cm.exception.code, -32602)

    def test_closing_client_releases_its_associations(self):
        other = self.daemon.connect()
        other.call("associate", {"host": SIM, "port": PORT_BASIC_IO})
        other.close()
        time.sleep(0.5)
        self.assertEqual(self.call("listAssociations")["associations"], [])


class ModelAndDataTests(DaemonTestCase):
    def setUp(self):
        super().setUp()
        self.aid = self.associate(PORT_BASIC_IO)

    def test_browse(self):
        self.assertEqual(self.call("getServerDirectory", association=self.aid)["logicalDevices"], [LD])
        lns = self.call("getLogicalDeviceDirectory", association=self.aid, logicalDevice=LD)["logicalNodes"]
        self.assertEqual(sorted(lns), ["GGIO1", "LLN0", "LPHD1"])
        dos = self.call("getLogicalNodeDirectory", association=self.aid, reference=f"{LD}/GGIO1")["names"]
        self.assertIn("SPCSO1", dos)
        self.assertIn("AnIn1", dos)
        ds = self.call("getLogicalNodeDirectory", association=self.aid, reference=f"{LD}/LLN0", acsiClass="dataSet")
        self.assertIn("Events", ds["names"])
        urcb = self.call("getLogicalNodeDirectory", association=self.aid, reference=f"{LD}/LLN0", acsiClass="urcb")
        self.assertIn("EventsRCB01", urcb["names"])
        with self.assertRaises(RpcError) as cm:
            self.call("getLogicalNodeDirectory", association=self.aid, reference=f"{LD}/LLN0", acsiClass="bogus")
        self.assertEqual(cm.exception.code, -32602)

    def test_data_directory_and_definition(self):
        entries = self.call("getDataDirectory", association=self.aid, reference=f"{LD}/GGIO1.AnIn1")["entries"]
        self.assertEqual({(e["name"], e["fc"]) for e in entries}, {("mag", "MX"), ("q", "MX"), ("t", "MX")})
        d = self.call("getDataDefinition", association=self.aid, reference=f"{LD}/GGIO1.AnIn1", fc="MX")["definition"]
        self.assertEqual(d["type"], "structure")
        q = next(c for c in d["components"] if c["name"] == "q")
        self.assertEqual((q["type"], q["size"]), ("bitString", 13))

    def test_get_values(self):
        r = self.call("getDataValues", association=self.aid, items=[
            {"reference": f"{LD}/GGIO1.AnIn1.mag.f", "fc": "MX"},
            {"reference": f"{LD}/GGIO1.SPCSO1.stVal", "fc": "ST"},
            {"reference": f"{LD}/GGIO1.NoSuchThing", "fc": "ST"},
        ])["results"]
        self.assertEqual(r[0]["value"]["type"], "float")
        self.assertEqual(r[1]["value"]["type"], "boolean")
        self.assertIn("error", r[2])
        self.assertEqual(r[2]["error"]["data"]["serviceError"], "instance-not-available")

    def test_bad_fc(self):
        with self.assertRaises(RpcError) as cm:
            self.call("getDataValues", association=self.aid, items=[{"reference": f"{LD}/GGIO1.AnIn1", "fc": "XX"}])
        self.assertEqual(cm.exception.code, -32602)

    def test_set_values(self):
        r = self.call("setDataValues", association=self.aid, items=[
            {"reference": f"{LD}/GGIO1.SPCSO1.stVal", "fc": "ST", "value": {"type": "boolean", "value": True}},
            {"reference": f"{LD}/GGIO1.NamPlt.vendor", "fc": "DC", "value": {"type": "visibleString", "value": "x"}},
        ])["results"]
        self.assertEqual(r[0]["error"]["data"]["serviceError"], "access-violation")
        self.assertEqual(r[1], {})
        with self.assertRaises(RpcError) as cm:
            self.call("setDataValues", association=self.aid, items=[
                {"reference": f"{LD}/GGIO1.NamPlt.vendor", "fc": "DC", "value": {"type": "nonsense"}}])
        self.assertEqual(cm.exception.code, -32602)

    def test_data_sets(self):
        members = self.call("getDataSetDirectory", association=self.aid, dataSet=f"{LD}/LLN0.Events")["members"]
        self.assertEqual(members[0], {"reference": f"{LD}/GGIO1.SPCSO1.stVal", "fc": "ST"})
        values = self.call("getDataSetValues", association=self.aid, dataSet=f"{LD}/LLN0.Events")["values"]
        self.assertEqual(len(values), 4)

        for name in ("@TestDS", f"{LD}/LLN0.TestDS"):
            with self.subTest(dataSet=name):
                self.call("createDataSet", association=self.aid, dataSet=name, members=[
                    {"reference": f"{LD}/GGIO1.AnIn1", "fc": "MX"}, {"reference": f"{LD}/GGIO1.SPCSO1.stVal", "fc": "ST"}])
                d = self.call("getDataSetDirectory", association=self.aid, dataSet=name)
                self.assertEqual(len(d["members"]), 2)
                self.assertTrue(d["deletable"])
                self.assertEqual(len(self.call("getDataSetValues", association=self.aid, dataSet=name)["values"]), 2)
                self.call("deleteDataSet", association=self.aid, dataSet=name)
                with self.assertRaises(RpcError):
                    self.call("getDataSetDirectory", association=self.aid, dataSet=name)


class ReportingTests(DaemonTestCase):
    def setUp(self):
        super().setUp()
        self.aid = self.associate(PORT_BASIC_IO)

    def test_urcb_values(self):
        r = self.call("getURCBValues", association=self.aid, rcb=f"{LD}/LLN0.EventsRCB01")
        self.assertEqual(r["rcb"], f"{LD}/LLN0.RP.EventsRCB01")
        self.assertEqual(r["values"]["datSet"], f"{LD}/LLN0.Events")
        self.assertFalse(r["values"]["buffered"])

    def test_unbuffered_report(self):
        rcb = f"{LD}/LLN0.EventsRCB01"
        r = self.call("setURCBValues", association=self.aid, rcb=rcb, values={
            "resv": True, "datSet": f"{LD}/LLN0.Events", "trgOps": ["dataChange", "integrity", "gi"],
            "intgPd": 500, "optFlds": ["sequenceNumber", "timeStamp", "dataSet", "reasonForInclusion"],
            "rptEna": True, "gi": True})
        self.assertTrue(r["values"]["rptEna"])
        n = self.client.wait_notification("report", timeout=10)
        self.assertEqual(n["association"], self.aid)
        self.assertEqual(n["rcb"], f"{LD}/LLN0.RP.EventsRCB01")
        self.assertEqual(n["dataSet"], f"{LD}/LLN0.Events")
        self.assertTrue(n["values"])
        self.assertEqual(n["values"][0]["value"]["type"], "boolean")
        self.assertIn(n["values"][0]["reasons"][0], ("gi", "integrity", "dataChange"))
        self.call("setURCBValues", association=self.aid, rcb=rcb, values={"rptEna": False})

    def test_buffered_report_with_entry_id(self):
        rcb = f"{LD}/LLN0.EventsBRCB01"
        r = self.call("setBRCBValues", association=self.aid, rcb=rcb, values={
            "trgOps": ["integrity"], "intgPd": 500, "rptEna": True,
            "optFlds": ["sequenceNumber", "timeStamp", "entryId", "dataReference"]})
        self.assertTrue(r["values"]["buffered"])
        self.assertIn("entryId", r["values"]["optFlds"])
        n = self.client.wait_notification("report", timeout=10)
        self.assertEqual(len(n["values"]), 4)
        self.assertEqual([v["index"] for v in n["values"]], [0, 1, 2, 3])
        self.assertEqual((n["values"][0]["reference"], n["values"][0]["fc"]), (f"{LD}/GGIO1.SPCSO1.stVal", "ST"))
        self.assertRegex(n.get("entryId", ""), r"^[0-9a-f]{16}$")
        self.call("setBRCBValues", association=self.aid, rcb=rcb, values={"rptEna": False})


class ControlTests(DaemonTestCase):
    def setUp(self):
        super().setUp()
        self.aid = self.associate(PORT_CONTROL)

    def stval(self, n):
        r = self.call("getDataValues", association=self.aid,
                      items=[{"reference": f"{LD}/GGIO1.SPCSO{n}.stVal", "fc": "ST"}])
        return r["results"][0]["value"]["value"]

    def operate(self, n, value, method="operate", **extra):
        return self.call(method, association=self.aid, object=f"{LD}/GGIO1.SPCSO{n}",
                         ctlVal={"type": "boolean", "value": value}, **extra)

    def test_direct_normal(self):
        for value in (True, False):
            r = self.operate(1, value, originator={"orCat": 2, "orIdent": "tests"})
            self.assertEqual(r["controlModel"], "direct-with-normal-security")
            self.assertEqual(self.stval(1), value)

    def test_sbo_normal(self):
        r = self.call("select", association=self.aid, object=f"{LD}/GGIO1.SPCSO2")
        self.assertEqual(r["controlModel"], "sbo-with-normal-security")
        self.operate(2, True)
        self.assertTrue(self.stval(2))
        self.call("select", association=self.aid, object=f"{LD}/GGIO1.SPCSO2")
        self.call("cancel", association=self.aid, object=f"{LD}/GGIO1.SPCSO2")

    def test_direct_enhanced_command_termination(self):
        r = self.operate(3, True)
        self.assertEqual(r["controlModel"], "direct-with-enhanced-security")
        n = self.client.wait_notification("commandTermination", timeout=10)
        self.assertEqual(n["object"], f"{LD}/GGIO1.SPCSO3")
        self.assertTrue(n["success"])

    def test_sbo_enhanced(self):
        r = self.operate(4, True, method="selectWithValue")
        self.assertEqual(r["controlModel"], "sbo-with-enhanced-security")
        self.operate(4, True)
        n = self.client.wait_notification("commandTermination", timeout=10)
        self.assertEqual(n["object"], f"{LD}/GGIO1.SPCSO4")
        self.assertTrue(self.stval(4))

    def test_operate_without_select_fails(self):
        with self.assertRaises(RpcError) as cm:
            self.operate(2, True)
        self.assertEqual(cm.exception.data["controlModel"], "sbo-with-normal-security")
        self.assertIn("lastApplError", cm.exception.data)

    def test_time_activated_operate_requires_time(self):
        with self.assertRaises(RpcError) as cm:
            self.operate(1, True, method="timeActivatedOperate")
        self.assertEqual(cm.exception.code, -32602)

    def test_not_controllable(self):
        with self.assertRaises(RpcError) as cm:
            self.call("select", association=self.aid, object=f"{LD}/GGIO1.NoSuchObject")
        self.assertEqual(cm.exception.code, 1)

    def test_write_ctl_model(self):
        r = self.call("setDataValues", association=self.aid, items=[
            {"reference": f"{LD}/GGIO1.SPCSO1.ctlModel", "fc": "CF", "value": {"type": "int", "value": 1}}])
        self.assertEqual(r["results"], [{}])


class SettingGroupTests(DaemonTestCase):
    SGCB = "DEMOPROT/LLN0.SGCB"
    SET = "DEMOPROT/PTOC1.StrVal.setMag.f"

    def setUp(self):
        super().setUp()
        self.aid = self.associate(PORT_SG)

    def test_setting_groups(self):
        sg = self.call("getSGCBValues", association=self.aid, sgcb=self.SGCB)
        self.assertEqual(sg["numOfSG"], 5)
        self.call("selectActiveSG", association=self.aid, sgcb=self.SGCB, settingGroup=2)
        self.assertEqual(self.call("getSGCBValues", association=self.aid, sgcb=self.SGCB)["actSG"], 2)
        self.call("selectActiveSG", association=self.aid, sgcb=self.SGCB, settingGroup=1)

        self.call("selectEditSG", association=self.aid, sgcb=self.SGCB, settingGroup=3)
        self.assertEqual(self.call("getSGCBValues", association=self.aid, sgcb=self.SGCB)["editSG"], 3)
        before = self.call("getEditSGValue", association=self.aid, items=[{"reference": self.SET}])["results"][0]
        self.assertEqual(before["value"]["type"], "float")
        r = self.call("setEditSGValue", association=self.aid,
                      items=[{"reference": self.SET, "value": {"type": "float", "value": 123.5}}])
        self.assertEqual(r["results"], [{}])
        self.call("confirmEditSGValues", association=self.aid, sgcb=self.SGCB)
        self.call("selectEditSG", association=self.aid, sgcb=self.SGCB, settingGroup=3)
        after = self.call("getEditSGValue", association=self.aid, items=[{"reference": self.SET}])["results"][0]
        self.assertEqual(after["value"]["value"], 123.5)

    def test_invalid_group(self):
        with self.assertRaises(RpcError) as cm:
            self.call("selectActiveSG", association=self.aid, sgcb=self.SGCB, settingGroup=99)
        self.assertGreater(cm.exception.code, 0)


class FileTests(DaemonTestCase):
    def setUp(self):
        super().setUp()
        self.aid = self.associate(PORT_FILES)

    def test_directory_and_get(self):
        entries = self.call("getFileDirectory", association=self.aid)["entries"]
        sample = next(e for e in entries if e["name"] == "sample.txt")
        r = self.call("getFile", association=self.aid, file="sample.txt")
        data = base64.b64decode(r["data"])
        self.assertEqual(len(data), sample["size"])
        self.assertTrue(data.startswith(b"iec61850d simulator"))

    def test_get_file_limits(self):
        with self.assertRaises(RpcError) as cm:
            self.call("getFile", association=self.aid, file="sample.txt", maxSize=4)
        self.assertEqual(cm.exception.code, -32004)
        with self.assertRaises(RpcError) as cm:
            self.call("getFile", association=self.aid, file="missing.bin")
        self.assertGreater(cm.exception.code, 0)

    def test_set_and_delete(self):
        payload = os.urandom(3000)
        name = f"upload-{os.getpid()}.bin"
        self.call("setFile", association=self.aid, file=name, data=base64.b64encode(payload).decode())
        got = base64.b64decode(self.call("getFile", association=self.aid, file=name)["data"])
        self.assertEqual(got, payload)
        self.call("deleteFile", association=self.aid, file=name)
        names = [e["name"] for e in self.call("getFileDirectory", association=self.aid)["entries"]]
        self.assertNotIn(name, names)


if __name__ == "__main__":
    unittest.main()
