#!/usr/bin/env python3
"""
End-to-end test of the Domi system: a real domid hub plus simulated devices
(domi-sim runs the real device core). Covers discovery/adoption, switching,
button bindings with LED feedback, scenes, automations, interlocks, auto-off,
over-the-bus firmware update, offline detection, persistence across hub
restarts, the hub-down fallback and device removal.

    python3 tests/integration/test_system.py --build-dir build [-k name] [-v]

Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import binascii
import json
import os
import queue
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import urllib.error
import urllib.request
from pathlib import Path

TOKEN = "integration-test-token"
VERBOSE = False


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_for(cond, timeout=10.0, step=0.1, what="condition"):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        try:
            last = cond()
            if last:
                return last
        except Exception as e:  # noqa: BLE001 - keep polling
            last = e
        time.sleep(step)
    raise AssertionError(f"timeout waiting for {what} (last: {last!r})")


class Sim:
    """A simulated device process; stdout lines are collected in a queue."""

    def __init__(self, build: Path, work: Path, name: str, typ: str, tcp_port: int, *extra: str):
        self.name = name
        self.lines: list[str] = []
        self.lock = threading.Lock()
        self.args = [str(build / "domi-sim"), "--type", typ, "--tcp", f"127.0.0.1:{tcp_port}",
                     "--nvm", str(work / f"{name}.nvm"), *extra]
        self.start()

    def start(self):
        self.p = subprocess.Popen(self.args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True, bufsize=1)
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        for line in self.p.stdout:
            line = line.rstrip()
            if VERBOSE:
                print(f"    [{self.name}] {line}")
            with self.lock:
                self.lines.append(line)

    def send(self, cmd: str):
        self.p.stdin.write(cmd + "\n")
        self.p.stdin.flush()

    def has(self, text: str) -> bool:
        with self.lock:
            return any(text == l or l.startswith(text) for l in self.lines)

    def output(self, port: int):
        """Last reported state of an output (None if never reported)."""
        with self.lock:
            for l in reversed(self.lines):
                if l.startswith(f"OUT {port} "):
                    return l.endswith(" 1")
        return None

    def led(self, idx: int):
        with self.lock:
            for l in reversed(self.lines):
                if l.startswith(f"LED {idx} "):
                    return l.endswith(" 1")
        return None

    def clear(self):
        with self.lock:
            self.lines.clear()

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(5)
            except subprocess.TimeoutExpired:
                self.p.kill()


class Hub:
    def __init__(self, build: Path, work: Path):
        self.build, self.work = build, work
        self.http = free_port()
        self.tcp = free_port()
        self.cfg = work / "domid.json"
        self.cfg.write_text(json.dumps({
            "hub_id": 1, "data_dir": str(work / "data"), "web_root": str(work / "www"),
            "log_file": str(work / "domid.log"), "log_level": "debug",
            "http": {"bind": "127.0.0.1", "port": self.http, "api_token": TOKEN, "require_auth": True},
            "bus": {"serial": [], "wifi_enabled": True, "tcp_port": self.tcp, "discovery_port": free_port(),
                    "auto_adopt": False, "offline_after_s": 100},
        }))
        (work / "data").mkdir(exist_ok=True)
        (work / "www").mkdir(exist_ok=True)
        (work / "www/index.html").write_text("<html>domi</html>")
        self.p = None
        self.start()

    def start(self):
        self.out = open(self.work / "domid.out", "a")
        self.p = subprocess.Popen([str(self.build / "domid"), "-c", str(self.cfg)], stdout=self.out, stderr=subprocess.STDOUT)
        wait_for(lambda: self.get("/health", auth=False)["ok"], what="hub HTTP")

    def stop(self):
        if self.p and self.p.poll() is None:
            self.p.terminate()
            self.p.wait(10)
        self.out.close()

    def req(self, method, path, body=None, auth=True, raw=None, expect_error=False):
        url = f"http://127.0.0.1:{self.http}/api/v1{path}"
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        r = urllib.request.Request(url, data=data, method=method)
        if auth:
            r.add_header("Authorization", "Bearer " + TOKEN)
        if data is not None:
            r.add_header("Content-Type", "application/octet-stream" if raw is not None else "application/json")
        try:
            with urllib.request.urlopen(r, timeout=40) as resp:
                txt = resp.read().decode()
                return json.loads(txt) if txt else None
        except urllib.error.HTTPError as e:
            if expect_error:
                return {"_status": e.code, **json.loads(e.read().decode() or "{}")}
            raise AssertionError(f"{method} {path} -> {e.code}: {e.read().decode()}") from None

    def get(self, path, **kw):
        return self.req("GET", path, **kw)

    def post(self, path, body=None, **kw):
        return self.req("POST", path, body if body is not None else {}, **kw)

    def device(self, did):
        return self.get(f"/devices/{did}")

    def out_state(self, did, port):
        return next(o["state"] for o in self.device(did)["outputs"] if o["port"] == port)


class Ctx:
    pass


# --------------------------------------------------------------------------- tests
def adopt(c: Ctx, sim: Sim, name: str) -> int:
    def find():
        for p in c.hub.get("/pending"):
            if p["part_number"] == sim_pn(sim) and not p["adopting"]:
                return p
        return None
    p = wait_for(find, what=f"{name} pairing request")
    r = c.hub.post(f"/pending/{p['temp_id']}/adopt", {"name": name})
    did = r["id"] if "id" in r else r["device"]["id"]
    wait_for(lambda: sim.has("STATE READY"), what=f"{name} ready")
    wait_for(lambda: c.hub.device(did)["online"], what=f"{name} online")
    return did


def sim_pn(sim: Sim) -> str:
    return sim.args[sim.args.index("--pn") + 1]


def t_auth(c: Ctx):
    r = c.hub.req("GET", "/devices", auth=False, expect_error=True)
    assert r["_status"] == 401, r
    assert c.hub.get("/health", auth=False)["ok"]


def t_adopt(c: Ctx):
    c.relay = Sim(c.build, c.work, "relay", "relay", c.hub.tcp, "--outputs", "8", "--inputs", "2", "--pn", "T-RELAY")
    c.key = Sim(c.build, c.work, "key", "key", c.hub.tcp, "--inputs", "4", "--leds", "4", "--pn", "T-KEY")
    c.sense = Sim(c.build, c.work, "sense", "sense", c.hub.tcp, "--pn", "T-SENSE")
    c.rid = adopt(c, c.relay, "Panel")
    c.kid = adopt(c, c.key, "Hall key")
    c.sid = adopt(c, c.sense, "Hall sensor")
    devs = {d["id"]: d for d in c.hub.get("/devices")}
    assert devs[c.rid]["type"] == "relay" and len(devs[c.rid]["outputs"]) == 8
    assert devs[c.kid]["type"] == "key" and len(devs[c.kid]["inputs"]) == 4
    assert devs[c.rid]["fw_version"] == "1.0.0"
    assert c.hub.get("/pending") == []


def t_switch(c: Ctx):
    c.hub.post(f"/devices/{c.rid}/outputs/1", {"state": "on"})
    wait_for(lambda: c.relay.output(1) is True, what="relay port 1 on")
    assert c.hub.out_state(c.rid, 1) is True
    c.hub.post(f"/devices/{c.rid}/outputs/1", {"state": "off"})
    wait_for(lambda: c.relay.output(1) is False, what="relay port 1 off")
    c.hub.get(f"/simple/{c.rid}/2/toggle")
    wait_for(lambda: c.relay.output(2) is True, what="simple api toggle")
    assert c.hub.get(f"/simple/{c.rid}/2/state")["state"] is True
    c.hub.post(f"/devices/{c.rid}/outputs/3", {"pulse_ms": 300})
    wait_for(lambda: c.relay.output(3) is True, what="pulse on")
    wait_for(lambda: c.relay.output(3) is False, timeout=3, what="pulse off")
    r = c.hub.req("POST", f"/devices/{c.rid}/outputs/40", {"state": "on"}, expect_error=True)
    assert r["_status"] >= 400, r


def t_binding_and_led(c: Ctx):
    c.hub.post("/bindings", {"source": {"device": c.kid, "input": 0, "event": "click"},
                             "target": {"device": c.rid, "port": 4}, "action": "toggle", "led": 0})
    c.key.send("click 0")
    wait_for(lambda: c.relay.output(4) is True, what="button toggles relay on")
    wait_for(lambda: c.key.led(0) is True, what="key LED mirrors relay")
    c.key.send("click 0")
    wait_for(lambda: c.relay.output(4) is False, what="button toggles relay off")
    wait_for(lambda: c.key.led(0) is False, what="key LED off")
    # long press bound to "off" only fires on long press
    c.hub.post("/bindings", {"source": {"device": c.kid, "input": 1, "event": "long_press"},
                             "target": {"device": c.rid, "port": 2}, "action": "off"})
    c.key.send("click 1")
    time.sleep(0.8)
    assert c.relay.output(2) is True, "a click must not trigger the long-press binding"
    c.key.send("hold 1 1500")
    wait_for(lambda: c.relay.output(2) is False, timeout=5, what="long press turns port 2 off")


def t_scene(c: Ctx):
    s = c.hub.post("/scenes", {"name": "Evening", "actions": [
        {"device": c.rid, "port": 5, "state": "on"}, {"device": c.rid, "port": 6, "state": "on"}]})
    c.hub.post(f"/scenes/{s['id']}/run")
    wait_for(lambda: c.relay.output(5) and c.relay.output(6), what="scene outputs on")
    c.scene_id = s["id"]
    # a button event can run a scene through an automation
    off = c.hub.post("/scenes", {"name": "All off", "actions": [
        {"device": c.rid, "port": 5, "state": "off"}, {"device": c.rid, "port": 6, "state": "off"}]})
    c.hub.post("/automations", {"name": "door long press", "trigger": {"type": "input", "device": c.kid, "input": 3, "event": "long_press"},
                                "actions": [{"type": "scene", "scene": off["id"]}]})
    c.key.send("hold 3 1200")
    wait_for(lambda: c.relay.output(5) is False and c.relay.output(6) is False, timeout=5, what="input automation runs scene")


def t_automation(c: Ctx):
    c.hub.post("/automations", {"name": "motion light", "trigger": {"type": "sensor", "device": c.sid, "sensor": 1, "op": "==", "value": 1},
                                "actions": [{"type": "set", "device": c.rid, "port": 7, "state": "on"},
                                            {"type": "delay", "ms": 1000},
                                            {"type": "set", "device": c.rid, "port": 7, "state": "off"}]})
    c.sense.send("sensor 1 1")
    wait_for(lambda: c.relay.output(7) is True, timeout=8, what="automation turns port 7 on")
    wait_for(lambda: c.relay.output(7) is False, timeout=5, what="automation delay then off")
    wait_for(lambda: any(s["index"] == 1 and s.get("value") == 1 for s in c.hub.device(c.sid)["sensors"]), what="sensor value in API")
    c.sense.send("sensor 1 0")
    bad = c.hub.req("POST", "/automations", {"name": "x", "trigger": {"type": "nope"}, "actions": []}, expect_error=True)
    assert bad["_status"] == 400 and "trigger" in bad["error"], bad


def t_interlock_and_auto_off(c: Ctx):
    for p in (5, 6):
        c.hub.post(f"/devices/{c.rid}/outputs/{p}", {"state": "off"})
    c.hub.req("PATCH", f"/devices/{c.rid}/outputs/5", {"interlock_with": 6, "kind": "shutter_up"})
    c.hub.req("PATCH", f"/devices/{c.rid}/outputs/0", {"auto_off_s": 1})
    time.sleep(0.8)  # configuration push
    c.hub.post(f"/devices/{c.rid}/outputs/5", {"state": "on"})
    wait_for(lambda: c.relay.output(5) is True, what="shutter up on")
    c.hub.post(f"/devices/{c.rid}/outputs/6", {"state": "on"})
    wait_for(lambda: c.relay.output(6) is True, timeout=3, what="shutter down on")
    assert c.relay.output(5) is False, "interlock must switch the partner off first"
    c.hub.post(f"/devices/{c.rid}/outputs/0", {"state": "on"})
    wait_for(lambda: c.relay.output(0) is True, what="auto-off port on")
    wait_for(lambda: c.relay.output(0) is False, timeout=4, what="auto-off after 1 s")
    wait_for(lambda: c.hub.out_state(c.rid, 0) is False, what="hub sees auto-off")


def make_dfw(payload: bytes, dev_type: int, version: str) -> bytes:
    a, b, cc = (int(x) for x in version.split("."))
    hdr = bytearray(64)
    hdr[0:8] = b"DOMIFW1\0"
    hdr[8] = dev_type
    hdr[9] = 1
    struct.pack_into(">III", hdr, 12, (a << 16) | (b << 8) | cc, len(payload), binascii.crc32(payload))
    struct.pack_into(">I", hdr, 40, int(time.time()))
    struct.pack_into(">I", hdr, 60, binascii.crc32(bytes(hdr[:60])))
    return bytes(hdr) + payload


def t_firmware_update(c: Ctx):
    img = make_dfw(os.urandom(20000), 2, "1.0.1")
    c.hub.req("POST", "/firmware", raw=img)
    assert any(i["version"] == "1.0.1" for i in c.hub.get("/firmware"))
    corrupt = bytearray(img)
    corrupt[100] ^= 0xFF
    r = c.hub.req("POST", "/firmware", raw=bytes(corrupt), expect_error=True)
    assert r["_status"] == 400, r
    c.hub.post(f"/devices/{c.rid}/firmware", {})
    wait_for(lambda: any(j["device"] == c.rid and j["state"] == "done" for j in c.hub.get("/firmware/jobs")),
             timeout=40, what="firmware job done")
    wait_for(lambda: c.hub.device(c.rid)["fw_version"] == "1.0.1", what="new version reported")
    assert c.relay.has("FW OK")
    # the hub re-reads the relay states after the reboot
    wait_for(lambda: c.hub.device(c.rid)["online"], what="relay back online")


def t_offline_fault(c: Ctx):
    c.sense.stop()
    wait_for(lambda: not c.hub.device(c.sid)["online"], timeout=10, what="sensor offline")
    faults = c.hub.get("/faults?active=1")
    assert any(f["device"] == c.sid and f["name"] == "HUB_DEVICE_OFFLINE" for f in faults), faults
    c.sense.start()
    wait_for(lambda: c.hub.device(c.sid)["online"], timeout=15, what="sensor back online")
    c.hub.post("/faults/ack_all")
    assert c.hub.get("/faults?active=1") == []


def t_persistence(c: Ctx):
    before = c.hub.get("/bindings")
    c.hub.stop()
    c.hub.start()
    assert c.hub.get("/bindings") == before
    for did in (c.rid, c.kid, c.sid):
        wait_for(lambda did=did: c.hub.device(did)["online"], timeout=20, what=f"device {did} reconnects after hub restart")
    c.relay.clear()
    c.key.send("click 0")
    wait_for(lambda: c.relay.output(4) is not None, timeout=5, what="binding works after restart")


def t_fallback_when_hub_down(c: Ctx):
    # relay's own button 0 -> its port 3; this binding is stored in the relay itself
    c.hub.post("/bindings", {"source": {"device": c.rid, "input": 0, "event": "click"},
                             "target": {"device": c.rid, "port": 3}, "action": "toggle"})
    time.sleep(1.0)
    c.hub.post(f"/devices/{c.rid}/outputs/3", {"state": "off"})
    wait_for(lambda: c.relay.output(3) is False, what="port 3 off")
    c.relay.clear()
    c.hub.stop()
    # a closed TCP uplink makes the device declare the hub lost immediately
    wait_for(lambda: c.relay.has("STATE WAKING"), timeout=20, what="relay notices hub down")
    c.relay.send("click 0")
    wait_for(lambda: c.relay.output(3) is True, timeout=5, what="fallback binding works without hub")
    c.hub.start()
    wait_for(lambda: c.hub.device(c.rid)["online"], timeout=20, what="relay back")
    wait_for(lambda: c.hub.out_state(c.rid, 3) is True, timeout=5, what="hub learns state changed while it was down")


def t_remove_device(c: Ctx):
    c.hub.req("DELETE", f"/devices/{c.kid}")
    wait_for(lambda: c.key.has("UNPAIRED"), what="key factory reset")
    wait_for(lambda: any(p["part_number"] == "T-KEY" for p in c.hub.get("/pending")), timeout=10, what="key asks to pair again")
    assert all(b["source"]["device"] != c.kid for b in c.hub.get("/bindings")), "bindings of a removed device are deleted"


TESTS = [t_auth, t_adopt, t_switch, t_binding_and_led, t_scene, t_automation, t_interlock_and_auto_off,
         t_firmware_update, t_offline_fault, t_persistence, t_fallback_when_hub_down, t_remove_device]


def main() -> int:
    global VERBOSE
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", default="build")
    ap.add_argument("-k", help="run only tests whose name contains this (setup tests always run)")
    ap.add_argument("-v", action="store_true")
    ap.add_argument("--keep", action="store_true", help="keep the work directory")
    a = ap.parse_args()
    VERBOSE = a.v
    build = Path(a.build_dir).resolve()
    for b in ("domid", "domi-sim"):
        if not (build / b).exists():
            print(f"{build / b} missing: build first (make hub)")
            return 2
    work = Path(tempfile.mkdtemp(prefix="domi-it-"))
    c = Ctx()
    c.build, c.work = build, work
    c.hub = Hub(build, work)
    failed = 0
    sims = []
    try:
        for t in TESTS:
            if a.k and a.k not in t.__name__ and t not in (t_adopt,):
                continue
            t0 = time.time()
            try:
                t(c)
                print(f"ok   {t.__name__} ({time.time() - t0:.1f}s)", flush=True)
            except Exception:  # noqa: BLE001
                failed += 1
                print(f"FAIL {t.__name__}", flush=True)
                traceback.print_exc()
                if t is t_adopt:
                    break
    finally:
        for s in ("relay", "key", "sense"):
            if hasattr(c, s):
                getattr(c, s).stop()
        c.hub.stop()
        if failed or a.keep:
            print(f"work directory kept: {work} (hub log: {work / 'domid.log'})")
        else:
            shutil.rmtree(work, ignore_errors=True)
    print(f"\n{len(TESTS)} integration tests, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
