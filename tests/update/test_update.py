"""A real board takes its program from the hub, and goes back when the new one does not work.

uv run --env-file .env pytest update --profile esp32
"""
import hashlib
import time
from pathlib import Path

import pexpect
import pytest

NS = "namespaces/main/"
BUILT = Path(__file__).parent / "build" / "esp32" / "update.ino.bin"


def program(data, which, manner):
    """Another program: the two words changed, and the two sums at the end of an ESP32's file made right again."""
    out = bytearray(data)
    for name, word in ((b"WHICH:", which), (b"MANNER:", manner)):
        assert out.count(name) == 1
        at = out.index(name) + len(name)
        out[at:at + 5] = word.encode().ljust(5)
    assert hashlib.sha256(data[:-32]).digest() == data[-32:], "the file ends with its SHA-256"
    for old, new in zip(data[:-33], out[:-33]):
        out[-33] ^= old ^ new  # one byte: everything in it, XORed
    out[-32:] = hashlib.sha256(out[:-32]).digest()
    return bytes(out)


def name(data):
    return "x" + hashlib.md5(data).hexdigest()


def view(stage, id):
    return stage.call(NS + "devices/" + id)


def shows(stage, id, file, seconds=20):
    end = time.time() + seconds
    while time.time() < end:
        if (view(stage, id)["state"] or {}).get("program") == file:
            return True
        time.sleep(0.2)
    return False


def failed(stage, id, many, seconds=60):
    """What the board told about programs that did not work: so many by now, the oldest first."""
    end = time.time() + seconds
    while True:
        told = [e["data"] for e in view(stage, id)["events"] if e["type"] == "program-failed"][::-1]
        if len(told) >= many or time.time() > end:
            assert len(told) == many, told
            return told
        time.sleep(0.5)


def test_update(dut, stage):
    one = BUILT.read_bytes()
    two, three = program(one, "two", "good"), program(one, "three", "good")
    crash, mute = program(one, "bad", "crash"), program(one, "bad", "mute")
    made = stage.call(NS + "devices", {"name": "board"})
    give = lambda file: stage.call(NS + "desired", {"to": made["id"], "set": {"program": file}})

    # A test that was cut off leaves its address on the board, and the board goes on by itself: first it forgets.
    for _ in range(40):
        dut.write("forget\n")
        try:
            dut.expect_exact("FORGOTTEN", timeout=3)
            break
        except pexpect.TIMEOUT:
            pass
    dut.write("restart\n")
    dut.expect_exact("ADDRESS?", timeout=60)
    dut.write(f"begin {stage.ws}/{made['key']}\n")
    dut.expect_exact(f"PROGRAM one good {name(one)} trial=0", timeout=30)
    dut.expect_exact("LINE 1", timeout=30)
    assert shows(stage, made["id"], name(one)), "the board says which program it runs"

    started = time.time()
    give(stage.file(NS, "two", two))
    dut.expect_exact(f"PROGRAM two good {name(two)} trial=1", timeout=240)
    print(f"\n{len(two)} bytes, and running after {time.time() - started:.1f} s")
    assert shows(stage, made["id"], name(two), 30)
    assert view(stage, made["id"])["state"]["which"] == "two"
    time.sleep(1)
    dut.write("restart\n")
    dut.expect_exact(f"PROGRAM two good {name(two)} trial=0", timeout=60)  # it stays
    dut.expect_exact("LINE 1", timeout=30)

    # One that stops at once: started once, and the board is back with the program before, by itself.
    give(stage.file(NS, "crash", crash))
    dut.expect_exact(f"PROGRAM bad crash {name(crash)} trial=1", timeout=240)
    dut.expect_exact(f"PROGRAM two good {name(two)} trial=0", timeout=60)
    assert shows(stage, made["id"], name(two), 30)
    with pytest.raises(pexpect.TIMEOUT):
        dut.expect_exact("PROGRAM", timeout=10)  # and not again
    assert [(f["program"], f["why"]) for f in failed(stage, made["id"], 1)] == [(name(crash), "it did not work")]

    # One that runs, but never reaches the hub: the board waits as long as it was told, and goes back.
    give(stage.file(NS, "mute", mute))
    dut.expect_exact(f"PROGRAM bad mute {name(mute)} trial=1", timeout=240)
    dut.expect_exact(f"PROGRAM two good {name(two)} trial=0", timeout=60)
    assert shows(stage, made["id"], name(two), 30)
    assert [f["program"] for f in failed(stage, made["id"], 2)] == [name(crash), name(mute)]

    # Something that is no program at all is never started.
    give(stage.file(NS, "picture", b"\x89PNG" + bytes(100_000)))
    print(failed(stage, made["id"], 3)[2])

    # And a good one again, after all that.
    give(stage.file(NS, "three", three))
    dut.expect_exact(f"PROGRAM three good {name(three)} trial=1", timeout=240)
    assert shows(stage, made["id"], name(three), 30)
    told = stage.call(NS + "progress?to=" + made["id"])
    assert told["same"] == told["of"] == 1
    dut.write("forget\n")
    dut.expect_exact("FORGOTTEN", timeout=10)
