"""The library on a real board, against the stand-in: everything docs/guide/library.md of HubShip promises.

uv run --env-file .env pytest device --profile esp32         (see .env.example)
"""
import base64
import hashlib
import json
import os
import re
import time
import urllib.request
from datetime import datetime
from pathlib import Path

import pexpect
import pytest
from conftest import until

BUILT = Path(__file__).parent / "build" / "esp32" / "device.ino.bin"


def say(dut, line, answer=None, timeout=30):
    dut.write(line + "\n")
    return answer and dut.expect(answer, timeout=timeout)


def insist(dut, line, answer):
    """The board may be restarting, and then it hears nothing: say it again."""
    for _ in range(20):
        try:
            return say(dut, line, answer, 3)
        except pexpect.TIMEOUT:
            pass
    raise AssertionError(f"no answer to {line.split()[0]}")


def begin(dut, stand, id, hurry=10):
    insist(dut, f"begin {stand.connect} {id} {hurry}", "AS NEW")
    dut.expect_exact("PROGRAM one good", timeout=30)
    dut.expect_exact("LOG the line is open", timeout=30)
    assert until(lambda: stand.device(id).get("said")), "what can be moved is told first"


# One test: the sketch is written to the board once, and all of it uses that.
def test_device(dut, stand, liar):
    only = os.environ.get("ONLY", "").split()  # ONLY="refused away": just these parts
    for part in (both_ways, moved, refused, away, answer_lost, commands_once, kept, sleeping, silent, certificate, program, real, handed):
        if only and part.__name__ not in only:
            continue
        began = time.time()
        part(dut, stand if part is not certificate else liar)
        print(f"\n{part.__name__}: {time.time() - began:.0f} s")
    insist(dut, "forget", "FORGOTTEN")


def both_ways(dut, stand):
    insist(dut, f"begin {stand.connect} board 10", "AS NEW")
    dut.expect_exact("SETTINGS {}", timeout=40)  # right after connecting, before the line is open
    dut.expect_exact("LOG the line is open", timeout=30)
    say(dut, "send all 1")
    say(dut, "send all 2")
    say(dut, "sync", "SYNC 1")
    assert stand.temps("all") == [1, 2]
    stand.set("board", {"light": "on", "interval": 60})
    asked = time.time()
    dut.expect_exact('SETTINGS {"light":"on","interval":60}', timeout=10)
    assert time.time() - asked < 1, "there at once"
    stand.set("board", {"light": "off"})
    dut.expect_exact('SETTINGS {"light":"off","interval":60}', timeout=10)
    numbers = [stand.command("board", name, {"n": 5}) for name in ("beep", "no", "unknown")]
    dut.expect_exact("BEEP 5", timeout=10)
    assert until(lambda: [stand.result(n) for n in numbers] == ["succeeded", "failed", "failed"])
    say(dut, "change light on", "CHANGED")
    say(dut, 'report {"light":"on","interval":60}', "REPORTED")
    say(dut, "sync", "SYNC 1")
    d = stand.device("board")
    assert d["settings"] == d["state"] == {"light": "on", "interval": 60} and d["urls"] == 1 and d["model"].startswith("ESP32")
    assert any(a.startswith("HubShip-arduino/") for a in stand.seen()["agents"])
    say(dut, "fill many 300", "FILLED")
    say(dut, "sync", "SYNC 1")
    assert stand.temps("many") == list(range(300))


def moved(dut, stand):
    begin(dut, stand, "moved")
    buttons = {"beep": {}, "no": {}, "restart": {}}
    assert stand.device("moved")["controls"] == {"settings": {}, "commands": buttons}
    light, turn = {"light": {"type": "switch"}}, {"args": {"to": {"min": 0, "max": 180}}}
    say(dut, "controls " + json.dumps({"settings": light, "commands": {"restart": None, "turn": turn}}), "CONTROLS")
    assert until(lambda: stand.device("moved")["said"] == 2)
    assert stand.device("moved")["controls"] == {"settings": light, "commands": {"beep": {}, "no": {}, "restart": None, "turn": turn}}
    for _ in range(2):  # without that line it is another: told once, and then kept over the restart
        say(dut, "restart")
        dut.expect_exact("LOG the line is open", timeout=30)
        say(dut, "sync", "SYNC 1")
        assert stand.device("moved")["said"] == 3 and stand.device("moved")["controls"]["commands"] == buttons
    stand.tell(revoke="moved")
    assert until(lambda: stand.device("moved")["said"] == 4) and stand.device("moved")["urls"] == 2, "and anew on a new URL"


def refused(dut, stand):
    begin(dut, stand, "refused", 30)
    stand.tell(revoke="refused")
    say(dut, "send refused 1", "SENT")
    assert until(lambda: stand.temps("refused") == [1]) and stand.device("refused")["urls"] == 2
    stand.tell(refuse=2)
    stand.tell(revoke="refused")
    say(dut, "send refused 2", "SENT")
    first = int(dut.expect(r"again in (6\d|7\d) s", timeout=20).group(1))
    second = int(dut.expect(r"again in (1[2-5]\d) s", timeout=20).group(1))
    assert 60 <= first <= 76 and 120 <= second <= 151
    assert until(lambda: stand.temps("refused") == [1, 2])


def away(dut, stand):
    begin(dut, stand, "away")
    say(dut, "slowest", "SLOWEST")
    stand.tell(down=True)
    at = []
    for i in range(1, 6):
        say(dut, f"send away {i}", f"SENT {i}")
        at.append(time.time())
        time.sleep(1)
    dut.expect(r"again in \d+ s", timeout=20)
    m = say(dut, "slowest", r"SLOWEST (\d+) us, (.*)\n")
    print("\nthe slowest loop() while away:", m.group(1).decode(), "us;", m.group(2).decode())
    assert int(m.group(1)) < 50_000, "loop() returns at once, also while there is no connection"
    m = say(dut, "fill full 3000", r"FILLED held=(\d+) dropped=(\d+) free=(\d+)", 120)
    held, dropped, free = (int(m.group(i)) for i in (1, 2, 3))
    print("held", held, "dropped", dropped, "free", free)
    assert dropped and held + dropped == 3005 and free > 40_000
    stand.tell(down=False)
    assert until(lambda: len(stand.rows("full")) == held, 90), len(stand.rows("full"))
    assert stand.temps("full") == list(range(3000 - held, 3000)), "the oldest went, and nothing in between"
    # The same once more, with few enough to be kept: each with the time at which it was measured.
    stand.tell(down=True)
    at = []
    for i in range(5):
        say(dut, f"send kept {i}", f"SENT {i}")
        at.append(time.time())
        time.sleep(0.5)
    stand.tell(down=False)
    assert until(lambda: len(stand.rows("kept")) == 5, 60)
    for r, t in zip(stand.rows("kept"), at):
        assert abs(datetime.fromisoformat(r["time"].replace("Z", "+00:00")).timestamp() - t) < 0.5, (r, t)


def answer_lost(dut, stand):
    begin(dut, stand, "lost")
    stand.tell(forget=1)
    say(dut, "send lost 1", "SENT")
    assert until(lambda: stand.rows("lost") and stand.rows("lost")[0].get("replaced"))
    assert stand.temps("lost") == [1]


def commands_once(dut, stand):
    begin(dut, stand, "twice")
    number = stand.command("twice", "beep", {"n": 1})
    dut.expect_exact("BEEP 1", timeout=10)
    assert until(lambda: stand.result(number) == "succeeded")
    stand.tell(again="twice")
    assert until(lambda: len(stand.device("twice")["done"]) == 2)
    # One that restarts the board: the result goes out after the restart, and it does not restart once more.
    number = stand.command("twice", "restart")
    dut.expect_exact("RESTARTING", timeout=10)
    dut.expect_exact("LOG the line is open", timeout=30)
    assert until(lambda: stand.result(number) == "succeeded")
    stand.tell(again="twice")
    with pytest.raises(pexpect.TIMEOUT):
        dut.expect(r"RESTARTING|BEEP", timeout=3)
    assert stand.device("twice")["urls"] == 1, "its own URL was kept over the restart"


def kept(dut, stand):
    """One that is too late is not carried out."""
    stand.tell(down=True)
    dut.expect_exact("the line dropped", timeout=10)
    stand.command("twice", "beep", {"n": 2}, timeout=0.5)
    time.sleep(1)
    stand.tell(down=False)
    dut.expect_exact("LOG the line is open", timeout=60)
    with pytest.raises(pexpect.TIMEOUT):
        dut.expect_exact("BEEP", timeout=2)


def sleeping(dut, stand):
    begin(dut, stand, "sleeper")
    say(dut, "sleep 2", "SLEEP")
    time.sleep(1)
    stand.set("sleeper", {"interval": 5})
    dut.expect_exact("AWAKE", timeout=30)
    dut.expect_exact('SETTINGS {"interval":5}', timeout=30)
    print("\nafter sleeping:", dut.expect(r"SYNC 1 in (\d+) ms", timeout=30).group(1).decode(), "ms")
    assert stand.temps("sleeper") == [7] and stand.device("sleeper")["urls"] == 1
    stand.tell(down=True)
    say(dut, "send sleeper 8", "SENT")
    say(dut, "sync", "SYNC 0", 40)
    stand.tell(down=False)


def silent(dut, stand):
    begin(dut, stand, "silent", 30)
    with pytest.raises(pexpect.TIMEOUT):
        dut.expect("dropped", timeout=4)  # it is quiet, asks, and is answered
    stand.tell(mute=True)
    say(dut, "send silent 1", "SENT")
    dut.expect_exact("the line dropped: no answer", timeout=10)
    stand.tell(mute=False)
    assert until(lambda: stand.temps("silent") == [1])


def certificate(dut, liar):
    insist(dut, f"begin {liar.connect} liar 1", "AS NEW")
    print("\n", dut.expect(r"cannot reach HubShip \(([^\n]*)\)", timeout=60).group(1).decode())
    assert not liar.seen()["requests"], "not a word was said"
    # Somebody everybody vouches for. It is not HubShip, but it gets to answer.
    insist(dut, "begin https://hubship.github.io/nothing-here board 1", "AS NEW")
    dut.expect(r"the connection URL was refused \(40[45]\)", timeout=60)


def real(dut, stand):
    """Over the internet, with a certificate that is vouched for. TEST_CONNECT_URL: a connection URL of a HubShip on Cloudflare."""
    url = os.environ.get("TEST_CONNECT_URL")
    if not url:
        return print("\nno TEST_CONNECT_URL: not run")
    insist(dut, f"begin {url} arduino-test 1", "AS NEW")
    dut.expect_exact("LOG the line is open", timeout=60)
    say(dut, "fill test 50", "FILLED held=50")
    print("\nover the internet:", say(dut, "sync", r"SYNC 1 in (\d+) ms", 60).group(1).decode(), "ms")
    print(say(dut, "slowest", r"SLOWEST ([^\n]*)").group(1).decode())
    say(dut, "sleep 1", "SLEEP")
    print("after sleeping:", dut.expect(r"SYNC 1 in (\d+) ms", timeout=60).group(1).decode(), "ms")


def patched(data, which, manner):
    """Another program: the two words and the mark of the program changed, and the two sums at the end made right again."""
    out = bytearray(data)
    for name, word in ((b"WHICH:", which), (b"MANNER:", manner)):
        assert out.count(name) == 1
        at = out.index(name) + len(name)
        out[at:at + 5] = word.encode().ljust(5)
    assert any(out[0xB0:0xD0]), "the program carries the mark by which the library tells programs apart"
    out[0xB0:0xD0] = hashlib.sha256(f"{which} {manner}".encode()).digest()
    assert hashlib.sha256(data[:-32]).digest() == data[-32:], "the file ends with its SHA-256"
    for old, new in zip(data[:-33], out[:-33]):
        out[-33] ^= old ^ new  # one byte: everything in it, XORed
    out[-32:] = hashlib.sha256(out[:-32]).digest()
    return bytes(out)


def program(dut, stand):
    one = BUILT.read_bytes()
    base = stand.connect.rsplit("/", 1)[0]

    def give(version, data):
        stand.tell(file={"name": version, "base64": base64.b64encode(data).decode()})
        stand.tell(program={"to": "board2", "version": version, "url": f"{base}/file/{version}"})

    begin(dut, stand, "board2")
    began = time.time()
    give("2.0", patched(one, "two", "good"))
    dut.expect_exact("PROGRAM two good", timeout=180)
    print(f"\n{len(one)} bytes, and running after {time.time() - began:.0f} s")
    dut.expect_exact("program 2.0 stays", timeout=30)
    assert until(lambda: stand.device("board2")["version"] == "2.0")
    say(dut, "restart", "PROGRAM two good")
    dut.expect_exact("the line is open", timeout=30)
    # One that stops at once, and one that never connects: back to the one before, and not once more.
    for version, manner in (("3.0", "crash"), ("3.1", "mute")):
        give(version, patched(one, "bad", manner))
        dut.expect_exact(f"PROGRAM bad {manner}", timeout=180)
        dut.expect_exact("PROGRAM two good", timeout=60)
        dut.expect_exact(f"program {version} did not work", timeout=30)
        dut.expect_exact("the line is open", timeout=30)
        with pytest.raises(pexpect.TIMEOUT):
            dut.expect("PROGRAM|fetching", timeout=5)
        assert stand.device("board2")["version"] == "2.0"
    give("4.0", b"\x89PNG" + bytes(50_000))  # no program at all
    print(dut.expect(r"this is no program for this board: [^\n]*|the program [^\n]*", timeout=60).group(0).decode())
    give("5.0", patched(one, "five", "good"))  # and a good one again, after all that
    dut.expect_exact("PROGRAM five good", timeout=180)
    dut.expect_exact("program 5.0 stays", timeout=30)


def handed(dut, stand):
    """A program handed out from the console of a HubShip on Cloudflare. TEST_CONSOLE_FILE: a file with its console URL (no login there)."""
    file = os.environ.get("TEST_CONSOLE_FILE")
    if not file:
        return print("\nno TEST_CONSOLE_FILE: not run")
    console = Path(file).read_text().strip()
    origin = "/".join(console.split("/")[:3])

    def call(path, body=None):
        raw = body if isinstance(body, (bytes, type(None))) else json.dumps(body).encode()
        q = urllib.request.Request(f"{console}api/{path}", raw, {"Origin": origin, "User-Agent": "test", "Content-Type": "application/octet-stream"})
        with urllib.request.urlopen(q, timeout=60) as r:
            return json.load(r)

    def me():
        return next(d for d in call("devices")["devices"] if d["identifier"] == "handed")

    one, files = BUILT.read_bytes(), []

    def give(version, data):
        f = call(f"files?name=program-{version}.bin", data)
        files.append(f["id"])
        call("program", {"to": me()["id"], "version": version, "url": f"{origin}/{f['url']}"})

    connect = f"{origin}/{call('connections')['connect'][0]['url']}"
    insist(dut, f"begin {connect} handed 1", "AS NEW")
    dut.expect_exact("LOG the line is open", timeout=60)
    try:
        began = time.time()
        give("2.0", patched(one, "two", "good"))
        dut.expect_exact("PROGRAM two good", timeout=240)
        print(f"\n{len(one)} bytes, and running after {time.time() - began:.0f} s")
        dut.expect_exact("program 2.0 stays", timeout=60)
        assert until(lambda: me()["version"] == "2.0", 30)
        give("3.0", patched(one, "bad", "crash"))  # stops at once: back to the one before
        dut.expect_exact("PROGRAM bad crash", timeout=240)
        dut.expect_exact("PROGRAM two good", timeout=60)
        dut.expect_exact("program 3.0 did not work", timeout=60)
        dut.expect_exact("the line is open", timeout=60)
        assert me()["version"] == "2.0"
    finally:
        for f in files:
            call(f"files/{f}/remove", {})
        call(f"devices/{me()['id']}/remove", {})
