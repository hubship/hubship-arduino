"""The library against the product, by both roads.

uv run pytest device                                         on this machine (host-arduino-core)
uv run --env-file .env pytest device --profile esp32         a real board (see .env.example)
"""
import base64
import os
import socket
import time
import zlib
from urllib.parse import urlparse

import pexpect
import pytest

NS = "namespaces/main/"


def begin(dut, address):
    dut.write(f"begin {address}\n")
    dut.expect_exact("BEGIN 1")


def told(dut, line, answer, timeout=30):
    dut.write(line + "\n")
    dut.expect_exact(answer, timeout=timeout)


def prepared(stage, name):
    made = stage.call(NS + "devices", {"name": name})
    stage.call(NS + "desired", {"to": made["id"], "set": {"led": True, "every": 1}})
    first = stage.call(NS + "commands", {"to": made["id"], "name": "open", "args": {"sec": 2}, "ttl": 600})
    return made, first["id"]


def results(stage, made):
    view = stage.call(NS + "devices/" + made["id"])
    return view, {c["id"]: c.get("result") for c in view["commands"]}


def values(stage, made, name="temp"):
    dataset = stage.call(NS + "devices/" + made["id"])["dataset"]
    return stage.call(f"{NS}datasets/{dataset}/points?name={name}")["points"]


# One test: the sketch is written to the board (or started on this machine) once, and all of it uses that.
def test_device(dut, stage):
    dut.expect_exact("ADDRESS?", timeout=90)
    connected(dut, stage)
    told_at_once(dut, stage)
    same_key_twice(dut, stage)
    now_and_then(dut, stage)
    over_a_sleep(dut, stage)
    joining(dut, stage)
    files(dut, stage)
    relay(dut, stage)
    long_numbers(dut, stage)


def connected(dut, stage):
    made, first = prepared(stage, "connected")
    begin(dut, f"{stage.ws}/{made['key']}")
    dut.expect_exact("LINE 1", timeout=30)
    dut.expect_exact('DESIRED {"led":true}', timeout=10)
    dut.expect_exact('OPEN {"sec":2} sec=2', timeout=10)
    told(dut, "measured temp 20", "MEASURED 1")
    told(dut, "measured hum 55", "MEASURED 1")
    time.sleep(1.5)
    told(dut, "measured temp 21.5", "MEASURED 1")

    # Told while it is connected: there within the second, not at the next beat.
    started = time.time()
    stage.call(NS + "desired", {"to": made["id"], "set": {"led": False}})
    asked = time.time()
    dut.expect_exact('DESIRED {"led":false}', timeout=10)
    assert time.time() - asked < 3, f"the hub took {asked - started:.1f} s to answer, and it came {time.time() - asked:.1f} s later"
    second = stage.call(NS + "commands", {"to": made["id"], "name": "nothing-like-it"})["id"]
    told(dut, "event press", "EVENT 1")
    time.sleep(2.5)

    view, done = results(stage, made)
    assert view["every"] == 1 and view["online"]
    assert view["state"] == {"fw": "2", "led": False}
    assert (done[first], done[second]) == ('"opened"', '"no such command"')
    types = [e["type"] for e in view["events"] if e["kind"] == "device"]
    assert sorted(types) == ["boot", "press"]
    assert [p[1] for p in values(stage, made)] == [20, 21.5]
    assert [p[1] for p in values(stage, made, "hum")] == [55]
    with pytest.raises(pexpect.TIMEOUT):  # once
        dut.expect_exact("OPEN", timeout=2)

    # What a Board shows arrives as rows of a label and a value.
    stage.call(NS + "boards", {"name": "guests", "point": "temp", "of": made["id"], "to": made["id"]})
    dut.expect_exact("SHOW connected 21.5", timeout=10)

    # The owner gives it a new key: the line is cut, and the old key is refused from then on.
    stage.call(f"{NS}devices/{made['id']}/key", {})
    dut.expect_exact("LINE 0 code=4001", timeout=10)
    dut.expect_exact("PROBLEM refused: is the key right?", timeout=15)


# A meter that has counted for years: with the store for long numbers its last digits arrive; with the usual one they are rounded.
def long_numbers(dut, stage):
    meter = [12345678.9, 12345679.1, 0.1, -98765432.1]
    for how, kept in (("begin", [12345680, 12345680, 0.1, -98765430]), ("long", meter)):
        made = stage.call(NS + "devices", {"name": "meter " + how})
        dut.write(f"{how} {stage.ws}/{made['key']}\n")
        dut.expect_exact("BEGIN 1")
        dut.expect_exact("LINE 1", timeout=30)
        for v in meter:
            told(dut, f"measured temp {v}", "MEASURED 1")
            time.sleep(1.2)
        stage.call(NS + "desired", {"to": made["id"], "set": {"every": 1}})
        end = time.time() + 30
        while len(values(stage, made)) < 4 and time.time() < end:
            time.sleep(0.5)
        assert [p[1] for p in values(stage, made)] == kept, how
    # More at once than it holds: the oldest go, the rest arrives.
    told(dut, "fill 30", "FILLED 20 lost=", timeout=60)
    end = time.time() + 30
    while [p[1] for p in values(stage, made)][-1] != 129 and time.time() < end:
        time.sleep(0.5)
    assert [p[1] for p in values(stage, made)][4:] == [110 + i for i in range(20)]


def told_at_once(dut, stage):
    """It makes itself what was asked for, and says so without waiting for its pace (a minute, here)."""
    made = stage.call(NS + "devices", {"name": "follows"})
    begin(dut, f"{stage.ws}/{made['key']}")
    dut.expect_exact("LINE 1", timeout=30)
    time.sleep(2)  # what it says at first has gone
    assert stage.call(NS + "devices/" + made["id"])["every"] == 60
    stage.call(NS + "desired", {"to": made["id"], "set": {"led": True}})
    dut.expect_exact('DESIRED {"led":true}', timeout=10)
    until(lambda: stage.call(NS + "devices/" + made["id"])["state"].get("led") is True, 5)


def same_key_twice(dut, stage):
    """Another line comes with the same key: the board is cut off, says why, and stays away, so that it does not cut
    the other one off in turn."""
    made, _ = prepared(stage, "twin")
    begin(dut, f"{stage.ws}/{made['key']}")
    dut.expect_exact("LINE 1", timeout=30)
    at = urlparse(f"{stage.ws}/{made['key']}")
    other = socket.create_connection((at.hostname, at.port), timeout=10)  # only as much of a WebSocket as it takes to be let in
    try:
        other.sendall((f"GET {at.path} HTTP/1.1\r\nHost: {at.netloc}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       f"Sec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        assert other.recv(1024).startswith(b"HTTP/1.1 101")
        dut.expect_exact("LINE 0 code=4000", timeout=15)
        dut.expect_exact("PROBLEM another device has the same key", timeout=5)
        with pytest.raises(pexpect.TIMEOUT):  # it used to be back within a second or two
            dut.expect_exact("LINE 1", timeout=8)
    finally:
        other.close()


def now_and_then(dut, stage):
    made, first = prepared(stage, "now and then")
    begin(dut, f"{stage.http}/{made['key']}")
    told(dut, "measured temp 20", "MEASURED 1")
    dut.write("visit\n")
    dut.expect_exact('DESIRED {"led":true}', timeout=30)
    dut.expect_exact('OPEN {"sec":2} sec=2')
    dut.expect_exact("VISIT 1 every=1 wait=1 held=0", timeout=30)  # the Command's answer went back in the same visit
    view, done = results(stage, made)
    assert done[first] == '"opened"'
    assert view["state"] == {"fw": "2", "led": True}
    told(dut, "measured temp 21.5", "MEASURED 1")
    told(dut, "visit", "VISIT 1 every=1 wait=1 held=0")
    assert [p[1] for p in values(stage, made)] == [20, 21.5]

    stage.call(f"{NS}devices/{made['id']}/key", {})
    told(dut, "visit", "VISIT 0 every=1 wait=1 held=0 refused: is the key right?")


def over_a_sleep(dut, stage):
    """More than one message holds, measured before a sleep and told after it: all of it, in its place in time."""
    made, _ = prepared(stage, "sleeper")
    begin(dut, f"{stage.http}/{made['key']}")
    told(dut, "fill 35", "FILLED 35 lost=0")
    told(dut, "event late", "EVENT 1")
    filled = time.time()
    dut.write("sleep 5\n")
    dut.expect_exact("AWAKE", timeout=40)
    dut.expect_exact("BEGIN 1", timeout=40)
    told(dut, "measured temp 7", "MEASURED 1")
    told(dut, "visit", "VISIT 1 every=1 wait=1 held=0")
    got = values(stage, made)
    assert [p[1] for p in got] == [100 + i for i in range(35)] + [7]
    assert [p[1] for p in values(stage, made, "hum")] == list(range(35))
    assert abs(got[34][0] - filled) < 3 and got[35][0] - got[34][0] >= 4, "told with when it was, not with when it got through"
    late = [e for e in results(stage, made)[0]["events"] if e["type"] in ("late", "boot")]
    assert len(late) == 2 and all(abs(e["at"] - filled) < 8 for e in late)


def joining(dut, stage):
    made = stage.call(NS + "joining", {"many": 1, "hours": 1, "tags": ["new"]})
    told(dut, f"join {stage.http}/{made['key']} chip-1", "JOIN 1")
    dut.expect_exact("BEGIN 1")
    told(dut, "visit", "VISIT 1")
    assert [d["state"]["fw"] for d in stage.call(NS + "devices")["devices"] if d["tags"] == ["new"]] == ["2"]
    told(dut, f"join {stage.http}/{made['key']} chip-2", "JOIN 0 refused")


def files(dut, stage):
    """A file it should have, by both roads: whole, once, also when the line drops in the middle; then its State says so.
    One that is refused is let go."""
    data = [os.urandom(100_001), os.urandom(70_000)]
    ids = [stage.file(NS, f"picture{i}", d) for i, d in enumerate(data)]
    for road, base in (("connected", stage.ws), ("now and then", stage.http)):
        made = stage.call(NS + "devices", {"name": "screen, " + road})
        want = lambda **more: stage.call(NS + "desired", {"to": made["id"], "set": more})
        want(image=ids[0], sound=ids[1])
        begin(dut, f"{base}/{made['key']}")
        go = lambda: road == "connected" or dut.write("visit\n")
        go()
        lines = [dut.expect(r"(NO ROOM at=0|FILE (\S+) of=100001 crc=(\w+) parts=\d+)", timeout=60).group(0).decode() for _ in range(2)]
        assert any(f"FILE {ids[0]} of=100001 crc={zlib.crc32(data[0]):08x}" in l for l in lines), lines
        want(image=ids[1])
        go()
        dut.expect_exact(f"FILE {ids[1]} of=70000 crc={zlib.crc32(data[1]):08x}", timeout=60)
        for _ in range(50):
            view = stage.call(NS + "devices/" + made["id"])
            if view["state"].get("image") == ids[1]:
                break
            time.sleep(0.1)
        assert view["state"] == {"fw": "2", "image": ids[1]}, "said at once, not at the next beat"
        with pytest.raises(pexpect.TIMEOUT):  # neither of them again
            dut.expect(r"NO ROOM|FILE", timeout=2)


def relay(dut, stage):
    """Those behind a relay, by both roads: listed, let in by a person, and from then on devices like any other. What
    they say and are told is more than one message holds."""
    for road, base in (("connected", stage.ws), ("now and then", stage.http)):
        made = stage.call(NS + "devices", {"name": "relay, " + road})
        stage.call(NS + "desired", {"to": made["id"], "set": {"every": 1}})
        begin(dut, f"{base}/{made['key']}")
        many = [f"c{i}" for i in range(12)]
        for name in many:
            told(dut, f"behind {name}", "BEHIND 1")
        told(dut, "side c3 state door closed", "SIDE 1")
        go = lambda: road == "connected" or told(dut, "visit", "VISIT 1")
        mine = lambda: {d["name"]: d for d in stage.call(NS + "devices")["devices"] if d["via"] == made["id"]}
        go()
        until(lambda: len(mine()) == 12)
        ids = {name: d["id"] for name, d in mine().items()}
        assert set(ids) == set(many) and all(d["waiting"] for d in mine().values()), "listed, and waiting for a yes"

        for name in many:
            stage.call(f"{NS}devices/{ids[name]}/approve", {})
            stage.call(NS + "desired", {"to": ids[name], "set": {"note": "n" * 220}})  # 12 of these are more than HUBSHIP_BUFFER
        stage.call(NS + "desired", {"to": ids["c7"], "set": {"led": True}})
        for name in many:
            told(dut, f"side {name} fill 30", "SIDE 1 held=30")
        told(dut, "side c9 event press", "SIDE 1")
        told(dut, "measured temp 20", "MEASURED 1")
        first = stage.call(NS + "commands", {"to": ids["c5"], "name": "open", "args": 7, "ttl": 600})["id"]
        if road == "now and then":
            dut.write("visit\n")
        dut.expect_exact("SIDE OPEN 7", timeout=60)
        if road == "now and then":
            dut.expect_exact("VISIT 1", timeout=60)  # all of it in one visit
        for name in many:
            got = lambda: [p[1] for p in values(stage, {"id": ids[name]})]
            if road == "connected":
                until(lambda: len(got()) >= 30)
            assert sorted(got()) == [100 + i for i in range(30)], name  # all of the same moment: in any order
        until(lambda: results(stage, {"id": ids["c5"]})[1][first] == '"opened"', 60 if road == "connected" else 1)
        assert mine()["c3"]["state"] == {"door": "closed"}
        assert [e["type"] for e in stage.call(NS + "devices/" + ids["c9"])["events"] if e["kind"] == "device"] == ["press"]
        assert [p[1] for p in values(stage, made)] == [20]
        with pytest.raises(pexpect.TIMEOUT):  # once
            dut.expect_exact("SIDE OPEN", timeout=2)


def until(true, seconds=60):
    end = time.time() + seconds
    while not true():
        assert time.time() < end, "it did not come to that"
        time.sleep(0.2)
