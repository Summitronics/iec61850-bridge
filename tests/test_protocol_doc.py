"""Keeps protocol/iec61850d.openrpc.json in step with the daemon. Needs no simulator."""

import json
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOC = os.path.join(ROOT, "protocol", "iec61850d.openrpc.json")
BUILTINS = {"protocol.hello", "daemon.shutdown", "listAssociations"}
NOTIFICATIONS = {"report", "connectionLost", "commandTermination", "goose"}


def read(*parts):
    with open(os.path.join(ROOT, *parts)) as f:
        return f.read()


class ProtocolDocTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.doc = json.loads(read("protocol", "iec61850d.openrpc.json"))

    def test_version_matches_daemon(self):
        cmake = read("CMakeLists.txt")
        m = re.search(r'IEC61850D_PROTOCOL_VERSION="([0-9.]+)"', cmake) or \
            re.search(r'IEC61850D_PROTOCOL_VERSION\s+"([0-9.]+)"', cmake)
        self.assertIsNotNone(m, "protocol version not found in CMakeLists.txt")
        self.assertEqual(self.doc["info"]["version"], m.group(1))

    def test_methods_match_service_table(self):
        table = set(re.findall(r'\{"([A-Za-z.]+)", svc_\w+\}', read("src", "services.c")))
        documented = {m["name"] for m in self.doc["methods"]}
        self.assertEqual(documented, table | BUILTINS)

    def test_notifications(self):
        self.assertEqual({n["name"] for n in self.doc["x-notifications"]}, NOTIFICATIONS)
        sent = set(re.findall(r'client_notify\([^,]+,\s*"(\w+)"', read("src", "services.c")))
        self.assertLessEqual(sent, NOTIFICATIONS)

    def test_refs_resolve(self):
        def walk(node):
            if isinstance(node, dict):
                for k, v in node.items():
                    if k == "$ref":
                        yield v
                    else:
                        yield from walk(v)
            elif isinstance(node, list):
                for v in node:
                    yield from walk(v)

        for ref in walk(self.doc):
            self.assertTrue(ref.startswith("#/"), ref)
            node = self.doc
            for part in ref[2:].split("/"):
                self.assertIn(part, node, ref)
                node = node[part]

    def test_error_codes_match_header(self):
        header = read("src", "daemon.h")
        for err in self.doc["components"]["errors"].values():
            self.assertRegex(header, rf"\({err['code']}\)")


if __name__ == "__main__":
    unittest.main()
