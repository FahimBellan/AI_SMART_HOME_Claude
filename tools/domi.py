#!/usr/bin/env python3
"""
domi.py - one tool to build, install, flash and test the Domi system.

    Hub (Raspberry Pi / any Linux):
      domi.py hub build [--sanitize] [--release]      build domid, domictl, domi-sim, tests
      domi.py hub test                                 unit + integration tests
      domi.py hub install [--config FILE]              install on THIS machine (run with sudo)
      domi.py hub deploy pi@192.168.1.50 [--config F]  copy sources to a Pi, build and install there
      domi.py hub token                                print the API token of the local hub

    Device firmware (needs arduino-cli, see docs/09_Install_and_Test.md):
      domi.py fw boards                                list supported boards
      domi.py fw setup                                 install the arduino-cli cores
      domi.py fw build relay --board mega [--uplink-port 1]
      domi.py fw build key --board nano --pulldown-11 [--old-bootloader]
      domi.py fw build sense --board esp32 --wifi SSID PASS [--dht22]
      domi.py fw flash key --board nano --port /dev/ttyUSB0 [build options]
      domi.py fw package build/fw/relay-esp32/DomiRelay.ino.bin --type relay --version 1.0.1 [--pn DR-ESP32]
      domi.py fw avr-check                             compile check of all AVR targets with avr-gcc

    Simulation (no hardware needed):
      domi.py sim demo                                 hub + 2 relays + 2 keys + 1 sensor, opens the web UI
      domi.py sim device --type key --tcp 127.0.0.1:47801

    domi.py doctor                                     check that the required tools are installed

Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import binascii
import json
import os
import shlex
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"

DEVICE_TYPES = {"key": 1, "relay": 2, "hub": 3, "sense": 4}
SKETCHES = {"key": "DomiKey", "relay": "DomiRelay", "sense": "DomiSense"}

# board name -> (FQBN, has OTA over the bus, arduino-cli core, extra board-manager URL)
BOARDS = {
    "nano":   ("arduino:avr:nano:cpu=atmega328", False, "arduino:avr", None),
    "uno":    ("arduino:avr:uno", False, "arduino:avr", None),
    "mega":   ("arduino:avr:mega:cpu=atmega2560", False, "arduino:avr", None),
    "esp32":  ("esp32:esp32:esp32", True, "esp32:esp32",
               "https://espressif.github.io/arduino-esp32/package_esp32_index.json"),
    "pico":   ("rp2040:rp2040:rpipico:flash=2097152_1048576", True, "rp2040:rp2040",
               "https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json"),
    "pico_w": ("rp2040:rp2040:rpipicow:flash=2097152_1048576", True, "rp2040:rp2040",
               "https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json"),
}


# --------------------------------------------------------------------------- helpers
class DomiError(Exception):
    pass


def info(msg: str) -> None:
    print(f"\033[1;34m==>\033[0m {msg}", flush=True)


def warn(msg: str) -> None:
    print(f"\033[1;33mwarning:\033[0m {msg}", file=sys.stderr, flush=True)


def run(cmd: list[str], cwd: Path | None = None, check: bool = True, env: dict | None = None) -> int:
    print("   $ " + " ".join(shlex.quote(c) for c in cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd, env=env)
    if check and r.returncode != 0:
        raise DomiError(f"command failed with exit code {r.returncode}: {cmd[0]}")
    return r.returncode


def need(tool: str, hint: str) -> str:
    p = shutil.which(tool)
    if not p:
        raise DomiError(f"'{tool}' not found. {hint}")
    return p


def parse_version(v: str) -> int:
    parts = v.split(".")
    if len(parts) != 3 or not all(p.isdigit() and int(p) < 256 for p in parts):
        raise DomiError(f"version must look like 1.2.3 (each part 0..255), got '{v}'")
    a, b, c = (int(p) for p in parts)
    return (a << 16) | (b << 8) | c


# --------------------------------------------------------------------------- hub
def hub_build(args) -> None:
    need("cmake", "Install it: sudo apt install cmake build-essential libssl-dev")
    bdir = Path(args.build_dir)
    cfg = ["cmake", "-S", str(ROOT), "-B", str(bdir),
           f"-DCMAKE_BUILD_TYPE={'Release' if args.release else 'RelWithDebInfo'}"]
    if args.sanitize:
        cfg.append("-DDOMI_SANITIZE=ON")
    run(cfg)
    run(["cmake", "--build", str(bdir), "-j", str(os.cpu_count() or 2)])
    info(f"built into {bdir}")


def hub_test(args) -> None:
    hub_build(args)
    run(["ctest", "--output-on-failure"], cwd=Path(args.build_dir))
    info("all tests passed")


def hub_install(args) -> None:
    if os.geteuid() != 0:
        raise DomiError("hub install must run as root: sudo tools/domi.py hub install")
    bdir = Path(args.build_dir)
    if not (bdir / "domid").exists():
        args.release = True
        args.sanitize = False
        hub_build(args)
    run(["cmake", "--install", str(bdir), "--prefix", "/usr"])
    # service user with access to serial ports and GPIO
    if subprocess.run(["id", "domi"], capture_output=True).returncode != 0:
        run(["useradd", "--system", "--no-create-home", "--shell", "/usr/sbin/nologin",
             "--groups", "dialout", "domi"])
    for grp in ("gpio", "dialout"):
        if subprocess.run(["getent", "group", grp], capture_output=True).returncode == 0:
            run(["usermod", "-aG", grp, "domi"], check=False)
    for d in ("/etc/domi", "/var/lib/domi", "/var/log/domi"):
        os.makedirs(d, exist_ok=True)
    run(["chown", "-R", "domi:domi", "/var/lib/domi", "/var/log/domi"])
    conf = Path("/etc/domi/domid.json")
    if args.config:
        shutil.copy(args.config, conf)
        info(f"installed config {args.config} -> {conf}")
    elif not conf.exists():
        shutil.copy(ROOT / "main_unit/config/domid.example.json", conf)
        info(f"installed example config -> {conf} (edit bus.serial for your wiring)")
    run(["/usr/bin/domid", "-c", str(conf), "--check-config"])
    run(["systemctl", "daemon-reload"])
    run(["systemctl", "enable", "--now", "domid.service"])
    time.sleep(2)
    run(["systemctl", "--no-pager", "status", "domid.service"], check=False)
    info("Domi Hub installed. Open http://<this-pi>:8080 on the tablet.")
    info("API token: sudo domid -c /etc/domi/domid.json --print-token")


def hub_deploy(args) -> None:
    need("ssh", "Install openssh-client.")
    need("rsync", "Install rsync.")
    target = args.target
    remote_dir = "~/domi-src"
    info(f"copying sources to {target}:{remote_dir}")
    run(["rsync", "-az", "--delete", "--exclude", "build/", "--exclude", ".git/",
         f"{ROOT}/", f"{target}:{remote_dir}/"])
    remote = (f"set -e; sudo apt-get install -y cmake build-essential libssl-dev python3 >/dev/null; "
              f"cd {remote_dir} && python3 tools/domi.py hub build --release && ")
    if args.config:
        run(["scp", args.config, f"{target}:{remote_dir}/deploy-config.json"])
        remote += "sudo python3 tools/domi.py hub install --config deploy-config.json"
    else:
        remote += "sudo python3 tools/domi.py hub install"
    run(["ssh", "-t", target, remote])


def hub_token(args) -> None:
    for p in (Path("/var/lib/domi/api_token"), Path.home() / ".config/domi/token"):
        try:
            print(p.read_text().strip())
            return
        except PermissionError:
            raise DomiError(f"no permission to read {p}: use sudo")
        except FileNotFoundError:
            continue
    raise DomiError("no token found (is the hub installed and started?)")


# --------------------------------------------------------------------------- firmware
def arduino_cli() -> str:
    return need("arduino-cli", "Install it: curl -fsSL https://raw.githubusercontent.com/arduino/"
                               "arduino-cli/master/install.sh | sh  (then: domi.py fw setup)")


def fw_boards(args) -> None:
    print(f"{'board':8} {'fqbn':36} over-the-bus update")
    for name, (fqbn, ota, _, _) in BOARDS.items():
        print(f"{name:8} {fqbn:36} {'yes' if ota else 'no (USB)'}")


def fw_setup(args) -> None:
    cli = arduino_cli()
    urls = sorted({u for (_, _, _, u) in BOARDS.values() if u})
    run([cli, "config", "init", "--overwrite"], check=False)
    for u in urls:
        run([cli, "config", "add", "board_manager.additional_urls", u], check=False)
    run([cli, "core", "update-index"])
    cores = sorted({c for (_, _, c, _) in BOARDS.values()})
    wanted = args.cores.split(",") if args.cores else cores
    for c in wanted:
        run([cli, "core", "install", c])
    info("arduino-cli cores installed")


def fw_defines(args) -> list[str]:
    d: list[str] = []
    if args.version:
        d.append(f"DOMI_FW_VERSION=0x{parse_version(args.version):06X}")
    if args.baud:
        d.append(f"DOMI_BAUD={args.baud}")
    if args.uplink_port is not None:
        d.append(f"DOMI_UPLINK_PORT={args.uplink_port}")
    if args.pulldown_11:
        d.append("DOMI_KEY_PULLDOWN_11=1")
    if args.relay_active_high:
        d.append("DOMI_RELAY_ACTIVE_HIGH=1")
    if args.rs485_de is not None:
        d.append(f"DOMI_RS485_DE={args.rs485_de}")
    if args.dht22:
        d.append("DOMI_SENSE_DHT22=1")
    if args.wifi:
        ssid, pw = args.wifi
        d += ["DOMI_USE_WIFI=1", f'DOMI_WIFI_SSID="{ssid}"', f'DOMI_WIFI_PASS="{pw}"']
    for x in args.define or []:
        d.append(x)
    return d


def fw_build(args) -> Path:
    cli = arduino_cli()
    if args.board not in BOARDS:
        raise DomiError(f"unknown board '{args.board}' (see: domi.py fw boards)")
    fqbn, ota, _, _ = BOARDS[args.board]
    if args.old_bootloader:
        if args.board != "nano":
            raise DomiError("--old-bootloader only applies to the Nano")
        fqbn = "arduino:avr:nano:cpu=atmega328old"
    if args.wifi and args.board not in ("esp32", "pico_w"):
        raise DomiError("--wifi needs a board with Wi-Fi (esp32 or pico_w)")
    if args.pulldown_11 and args.product != "key":
        raise DomiError("--pulldown-11 is a Domi Key option")
    sketch = ROOT / "firmware" / SKETCHES[args.product]
    out = BUILD / "fw" / f"{args.product}-{args.board}"
    out.mkdir(parents=True, exist_ok=True)
    flags = " ".join(f"-D{x}" for x in fw_defines(args))
    cmd = [cli, "compile", "--fqbn", fqbn, "--output-dir", str(out),
           "--library", str(ROOT / "common"),
           "--library", str(ROOT / "firmware/libraries/DomiPlatform"),
           "--warnings", "default"]
    if flags:
        cmd += ["--build-property", f"compiler.cpp.extra_flags={flags}",
                "--build-property", f"compiler.c.extra_flags={flags}"]
    cmd.append(str(sketch))
    run(cmd)
    info(f"firmware built in {out}")
    if ota and args.version:
        binf = out / f"{SKETCHES[args.product]}.ino.bin"
        if binf.exists():
            pkg = out / f"{SKETCHES[args.product]}-{args.board}-{args.version}.dfw"
            package(binf, args.product, args.version, args.pn or "", pkg, 1)
    return out


def fw_flash(args) -> None:
    out = fw_build(args)
    cli = arduino_cli()
    fqbn = BOARDS[args.board][0]
    if args.old_bootloader:
        fqbn = "arduino:avr:nano:cpu=atmega328old"
    run([cli, "upload", "--fqbn", fqbn, "--port", args.port, "--input-dir", str(out),
         str(ROOT / "firmware" / SKETCHES[args.product])])
    info(f"flashed {args.product} on {args.port}. It will now appear under 'New devices' in the web UI.")


def package(binf: Path, product: str, version: str, pn: str, out: Path, hw_min: int) -> Path:
    data = binf.read_bytes()
    if not data:
        raise DomiError(f"{binf} is empty")
    hdr = bytearray(64)
    hdr[0:8] = b"DOMIFW1\0"
    hdr[8] = DEVICE_TYPES[product]
    hdr[9] = hw_min
    struct.pack_into(">III", hdr, 12, parse_version(version), len(data), binascii.crc32(data) & 0xFFFFFFFF)
    pnb = pn.encode()[:16]
    hdr[24:24 + len(pnb)] = pnb
    struct.pack_into(">I", hdr, 40, int(time.time()))
    struct.pack_into(">I", hdr, 60, binascii.crc32(bytes(hdr[0:60])) & 0xFFFFFFFF)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bytes(hdr) + data)
    info(f"firmware package {out} ({product} {version}, {len(data)} bytes)")
    return out


def fw_package(args) -> None:
    binf = Path(args.binary)
    out = Path(args.out) if args.out else binf.with_name(f"{args.type}-{args.version}.dfw")
    package(binf, args.type, args.version, args.pn or "", out, args.hw_min)


def fw_avr_check(args) -> None:
    need("avr-gcc", "Install it: sudo apt install gcc-avr avr-libc")
    core = Path(args.core) if args.core else BUILD / "ext/ArduinoCore-avr"
    if not core.exists():
        need("git", "Install git.")
        run(["git", "clone", "--depth", "1", "https://github.com/arduino/ArduinoCore-avr.git", str(core)])
    run(["bash", str(ROOT / "tools/ci/avr_compile_check.sh"), str(core), str(BUILD / "avr")])


# --------------------------------------------------------------------------- simulation
def sim_device(args, rest: list[str]) -> None:
    sim = Path(args.build_dir) / "domi-sim"
    if not sim.exists():
        raise DomiError("domi-sim not built: run domi.py hub build")
    os.execv(str(sim), [str(sim)] + rest)


def sim_demo(args) -> None:
    bdir = Path(args.build_dir)
    if not (bdir / "domid").exists():
        hub_build(args)
    work = Path(args.dir or tempfile.mkdtemp(prefix="domi-demo-"))
    (work / "data").mkdir(parents=True, exist_ok=True)
    cfg = {
        "hub_id": 1, "data_dir": str(work / "data"), "web_root": str(ROOT / "main_unit/web"),
        "log_file": str(work / "domid.log"), "log_level": "info",
        "http": {"bind": "0.0.0.0", "port": args.port, "require_auth": False},
        "bus": {"serial": [], "wifi_enabled": True, "tcp_port": args.port + 1,
                "discovery_port": args.port + 2, "auto_adopt": True},
    }
    (work / "domid.json").write_text(json.dumps(cfg, indent=2))
    procs: list[subprocess.Popen] = []
    try:
        procs.append(subprocess.Popen([str(bdir / "domid"), "-c", str(work / "domid.json")]))
        time.sleep(1.0)
        devices = [("relay", ["--outputs", "16", "--pn", "DR-1ST-FLOOR"], "relay1"),
                   ("relay", ["--outputs", "16", "--pn", "DR-2ND-FLOOR"], "relay2"),
                   ("key", ["--inputs", "6"], "key-hall"),
                   ("key", ["--inputs", "4"], "key-kitchen"),
                   ("sense", [], "sense-hall")]
        for typ, extra, name in devices:
            procs.append(subprocess.Popen(
                [str(bdir / "domi-sim"), "--type", typ, "--tcp", f"127.0.0.1:{args.port + 1}",
                 "--nvm", str(work / f"{name}.nvm"), "--quiet"] + extra,
                stdin=subprocess.DEVNULL, stdout=open(work / f"{name}.log", "w"), stderr=subprocess.STDOUT))
        info(f"demo running: web UI http://localhost:{args.port}  (files in {work})")
        info(f"CLI: {bdir}/domictl --port {args.port} devices      Ctrl-C to stop")
        while all(p.poll() is None for p in procs):
            time.sleep(0.5)
        raise DomiError("a demo process exited unexpectedly, see logs in " + str(work))
    except KeyboardInterrupt:
        pass
    finally:
        for p in procs:
            if p.poll() is None:
                p.send_signal(signal.SIGTERM)
        for p in procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()


# --------------------------------------------------------------------------- doctor
def doctor(args) -> None:
    checks = [
        ("cmake", "hub build", "sudo apt install cmake"),
        ("g++", "hub build", "sudo apt install build-essential"),
        ("python3", "tests", "sudo apt install python3"),
        ("arduino-cli", "firmware build/flash", "https://arduino.github.io/arduino-cli/latest/installation/"),
        ("avr-gcc", "fw avr-check (optional)", "sudo apt install gcc-avr avr-libc"),
        ("rsync", "hub deploy", "sudo apt install rsync"),
        ("ssh", "hub deploy", "sudo apt install openssh-client"),
    ]
    ok = True
    for tool, use, hint in checks:
        p = shutil.which(tool)
        print(f"  {'ok ' if p else 'MISSING'} {tool:12} ({use}){'' if p else '  -> ' + hint}")
        ok &= bool(p) or "optional" in use
    ssl = any(Path(p).exists() for p in ("/usr/include/openssl/ssl.h",))
    print(f"  {'ok ' if ssl else 'MISSING'} libssl-dev   (HTTPS firmware download){'' if ssl else '  -> sudo apt install libssl-dev'}")
    if not ok:
        raise DomiError("some required tools are missing")


# --------------------------------------------------------------------------- CLI
def main() -> int:
    ap = argparse.ArgumentParser(prog="domi.py", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build-dir", default=str(BUILD))
    sub = ap.add_subparsers(dest="area", required=True)

    hub = sub.add_parser("hub").add_subparsers(dest="cmd", required=True)
    for name, fn in (("build", hub_build), ("test", hub_test)):
        p = hub.add_parser(name)
        p.add_argument("--sanitize", action="store_true")
        p.add_argument("--release", action="store_true")
        p.set_defaults(fn=fn)
    p = hub.add_parser("install")
    p.add_argument("--config")
    p.set_defaults(fn=hub_install, sanitize=False, release=True)
    p = hub.add_parser("deploy")
    p.add_argument("target", help="user@host of the Raspberry Pi")
    p.add_argument("--config")
    p.set_defaults(fn=hub_deploy)
    hub.add_parser("token").set_defaults(fn=hub_token)

    fw = sub.add_parser("fw").add_subparsers(dest="cmd", required=True)
    fw.add_parser("boards").set_defaults(fn=fw_boards)
    p = fw.add_parser("setup")
    p.add_argument("--cores", help="comma separated, default: all")
    p.set_defaults(fn=fw_setup)
    for name, fn in (("build", fw_build), ("flash", fw_flash)):
        p = fw.add_parser(name)
        p.add_argument("product", choices=sorted(SKETCHES))
        p.add_argument("--board", required=True, choices=sorted(BOARDS))
        if name == "flash":
            p.add_argument("--port", required=True, help="e.g. /dev/ttyUSB0")
        p.add_argument("--version", help="firmware version X.Y.Z (default from sketch)")
        p.add_argument("--pn", help="part number prefix for the .dfw package")
        p.add_argument("--baud", type=int)
        p.add_argument("--uplink-port", type=int, help="Mega: which SerialN goes towards the hub (0..3)")
        p.add_argument("--pulldown-11", action="store_true",
                       help="Domi Key on the existing house wiring: 11 buttons D2-D12 active-high")
        p.add_argument("--relay-active-high", action="store_true")
        p.add_argument("--rs485-de", type=int, help="RS-485 driver-enable pin")
        p.add_argument("--dht22", action="store_true", help="Domi Sense with DHT22 on its data pin")
        p.add_argument("--wifi", nargs=2, metavar=("SSID", "PASS"))
        p.add_argument("--old-bootloader", action="store_true", help="Nano clones with the old bootloader")
        p.add_argument("-D", "--define", action="append", help="extra -D define")
        p.set_defaults(fn=fn)
    p = fw.add_parser("package")
    p.add_argument("binary")
    p.add_argument("--type", required=True, choices=sorted(SKETCHES))
    p.add_argument("--version", required=True)
    p.add_argument("--pn")
    p.add_argument("--hw-min", type=int, default=1)
    p.add_argument("--out")
    p.set_defaults(fn=fw_package)
    p = fw.add_parser("avr-check")
    p.add_argument("--core", help="path to an ArduinoCore-avr checkout (default: cloned into build/ext)")
    p.set_defaults(fn=fw_avr_check)

    sim = sub.add_parser("sim").add_subparsers(dest="cmd", required=True)
    p = sim.add_parser("demo")
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--dir")
    p.set_defaults(fn=sim_demo, sanitize=False, release=False)
    sim.add_parser("device", add_help=False).set_defaults(fn=None)

    sub.add_parser("doctor").set_defaults(fn=doctor)

    argv = sys.argv[1:]
    # "sim device" passes everything through to domi-sim
    if len(argv) >= 2 and argv[0] == "sim" and argv[1] == "device":
        ns = argparse.Namespace(build_dir=str(BUILD))
        try:
            sim_device(ns, argv[2:])
        except DomiError as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
    args = ap.parse_args(argv)
    try:
        args.fn(args)
    except DomiError as e:
        print(f"\033[1;31merror:\033[0m {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
