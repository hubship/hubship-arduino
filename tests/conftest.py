"""The place the sketch talks to: test/stand-in.mjs of github.com/HubShip/HubShip, reachable from the local network."""
import json
import os
import ssl
import subprocess
import time
import urllib.request
from pathlib import Path

import pytest

# Where that repository is: HUBSHIP says it, or both lie next to each other.
PLACES = [os.environ.get("HUBSHIP"), Path(__file__).resolve().parents[2] / "hubship"]
ROOT = next(Path(p) for p in PLACES if p and (Path(p) / "test" / "stand-in.mjs").exists())


class Stand:
    def __init__(self, *args):
        self.node = subprocess.Popen(["node", str(ROOT / "test" / "stand-in.mjs"), "--lan", *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.urls = json.loads(self.node.stdout.readline())
        self.connect = self.urls["connect"]

    def _ask(self, url, body=None):
        with urllib.request.urlopen(urllib.request.Request(url, None if body is None else json.dumps(body).encode()), timeout=20, context=ssl._create_unverified_context()) as r:
            return json.load(r)

    def tell(self, **command):
        self._ask(self.urls["test"], command)

    def seen(self):
        return self._ask(self.urls["test"])

    def set(self, to, items):
        self._ask(self.urls["api"] + "/settings", {"to": to, "set": items})

    def command(self, to, name, args=None, timeout=60):
        return self._ask(self.urls["api"] + "/commands", {"to": to, "name": name, "args": args or {}, "timeout": timeout})["id"]

    def result(self, number):
        return self._ask(f"{self.urls['api']}/commands/{number}")["result"]

    def device(self, id):
        return next((d for d in self.seen()["devices"] if d["identifier"] == id), None)

    def rows(self, channel):
        return self.seen()["channels"].get(channel, [])

    def temps(self, channel):
        return [r["data"]["temp"] for r in self.rows(channel)]

    def close(self):
        self.node.stdin.close()
        self.node.wait(timeout=20)


def until(fn, seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if fn():
            return True
        time.sleep(0.1)
    return False


@pytest.fixture(scope="session")
def stand():
    s = Stand("--port", "8895")
    yield s
    s.close()


@pytest.fixture(scope="session")
def liar():
    """Speaks TLS with a certificate nobody has vouched for."""
    s = Stand("--port", "8896", "--tls")
    yield s
    s.close()
