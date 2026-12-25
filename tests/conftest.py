"""The place the sketch talks to: the product, started by test/stage.mjs of github.com/hubship/hubship."""
import base64
import json
import os
import subprocess
from pathlib import Path

import pytest

# Where the product is: HUBSHIP says it; or this lies inside of it; or both lie next to each other.
_PLACES = [os.environ.get("HUBSHIP"), *Path(__file__).resolve().parents, Path(__file__).resolve().parents[2] / "hubship"]
ROOT = next(Path(p) for p in _PLACES if p and (Path(p) / "test" / "stage.mjs").exists())


class Stage:
    def __init__(self, mode):
        self.node = subprocess.Popen(["node", str(ROOT / "test" / "stage.mjs"), mode], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, cwd=ROOT)
        first = json.loads(self.node.stdout.readline() or "{}")
        assert first.get("ready"), "the product did not start"
        self.http, self.ws = first["http"], first["ws"]

    def call(self, path, body=None, expect=200):
        self.node.stdin.write(json.dumps({"path": path} | ({} if body is None else {"body": body})) + "\n")
        self.node.stdin.flush()
        answer = json.loads(self.node.stdout.readline())
        assert answer["status"] == expect, (path, answer)
        return answer["data"]

    def file(self, ns, name, data):
        self.node.stdin.write(json.dumps({"path": f"{ns}files?name={name}", "bytes": base64.b64encode(data).decode()}) + "\n")
        self.node.stdin.flush()
        answer = json.loads(self.node.stdout.readline())
        assert answer["status"] == 200, answer
        return answer["data"]["id"]

    def close(self):
        self.node.stdin.close()
        self.node.wait(timeout=120)


@pytest.fixture(scope="session")
def stage(request):
    board = "esp32" in str(request.config.getoption("--profile") or "")
    s = Stage(os.environ.get("TEST_STAGE") or ("lan" if board else "local"))
    yield s
    s.close()
