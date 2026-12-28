#!/usr/bin/env python3
"""What the Pi itself was doing, recorded so a problem in the car can be explained afterwards.

    ./install_service.sh report        the last few starts, told from the saved journal
    python health.py watch             the recorder (its own service, virtual-car-sound-health)

The recorder writes to the journal, which install_service.sh has kept on the SD card: what's on USB at
the start and every device that comes or goes, low voltage and throttling, Bluetooth, the two services
starting or stopping, and a line a minute, so a power cut shows as the record just ending. It needs
neither the engine nor the Bluetooth service. The Pi has no clock battery: the times of a start
without internet can be wrong, so the report gives how long each one ran as well.
"""
from __future__ import annotations

import json
import re
import subprocess
import sys
import time
from pathlib import Path

ENGINE, BLE, HEALTH = "virtual-car-sound", "virtual-car-sound-ble", "virtual-car-sound-health"
SAMPLE_SEC, ALIVE_SEC = 5.0, 60.0
HOT_C = 80.0
FLAGS = ((0, "LOW VOLTAGE now"), (1, "processor capped now"), (2, "slowed down now"), (3, "hot now"),
         (16, "low voltage earlier"), (17, "capped earlier"), (18, "slowed down earlier"), (19, "hot earlier"))
OBD_USB = ("0403:6015", "0403:6001", "067b:2303")       # as obd.find_adapter


def _run(*cmd) -> str:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        return ""


def _read(path) -> str:
    try:
        return Path(path).read_text().strip()
    except (OSError, UnicodeDecodeError):
        return ""


def power() -> int | None:
    """The firmware's throttling flags, None if this isn't a Pi."""
    text = _run("vcgencmd", "get_throttled").partition("=")[2] or \
        _read("/sys/devices/platform/soc/soc:firmware/get_throttled")
    try:
        return int(text, 16)
    except ValueError:
        return None


def describe(flags: int | None) -> str:
    if flags is None:
        return "power: unknown"
    return "power: " + (", ".join(name for bit, name in FLAGS if flags >> bit & 1) or "fine") + f" (0x{flags:x})"


def usb(root="/sys/bus/usb/devices") -> dict[str, str]:
    """What's plugged in: port -> name (hubs left out)."""
    found = {}
    for d in Path(root).glob("[0-9]*"):
        if ":" in d.name or _read(d / "bDeviceClass") == "09":
            continue
        ident = f"{_read(d / 'idVendor')}:{_read(d / 'idProduct')}"
        name = " ".join(filter(None, (_read(d / "manufacturer"), _read(d / "product")))) or "device"
        found[d.name] = f"{name} [{ident}]" + (" = the OBD dongle" if ident in OBD_USB else "")
    return found


def services() -> dict[str, str]:
    found = {}
    for unit in (ENGINE, BLE, "bluetooth"):
        shown = dict(line.partition("=")[::2] for line in
                     _run("systemctl", "show", unit, "-p", "ActiveState,SubState,NRestarts").splitlines())
        found[unit] = f"{shown.get('ActiveState', '?')}/{shown.get('SubState', '?')}, {shown.get('NRestarts', '?')} restarts"
    return found


def sample() -> dict:
    temp = _read("/sys/class/thermal/thermal_zone0/temp")
    return {"power": power(), "usb": usb(), "services": services(),
            "bluetooth": Path("/sys/class/bluetooth/hci0").exists(), "temp": int(temp) / 1000 if temp.isdigit() else None}


def changes(old: dict | None, new: dict) -> list[str]:
    """What to write down, going from one sample to the next (from nothing: everything)."""
    out = []
    before = old or {"power": -1, "usb": {}, "services": {}, "bluetooth": None, "temp": None}
    if new["power"] != before["power"]:
        out.append(describe(new["power"]))
    for port in sorted(before["usb"].keys() - new["usb"].keys()):
        out.append(f"USB: GONE from port {port}: {before['usb'][port]}")
    for port, name in sorted(new["usb"].items()):
        if before["usb"].get(port) != name:
            out.append(f"USB: {'on' if old is None else 'appeared on'} port {port}: {name}")
    if old is None and not any("OBD dongle" in n for n in new["usb"].values()):
        out.append("USB: no OBD dongle at the start")
    if new["bluetooth"] != before["bluetooth"]:
        out.append(f"Bluetooth radio: {'there' if new['bluetooth'] else 'MISSING'}")
    for unit, state in new["services"].items():
        if before["services"].get(unit) != state:
            out.append(f"service {unit}: {state}")
    hot, was = ((s["temp"] or 0) >= HOT_C for s in (new, before))
    if hot != was:
        out.append(f"temperature: {new['temp']:.0f} C" + (" - HOT" if hot else ""))
    return out


def uptime() -> float:
    return float((_read("/proc/uptime") or "0").split()[0])


def watch():
    print(f"health: recording, {uptime():.0f} s after the Pi started", flush=True)
    last, alive = None, time.monotonic()
    while True:
        now = sample()
        for line in changes(last, now):
            print(f"health: {line}", flush=True)
        last = now
        if time.monotonic() - alive >= ALIVE_SEC:
            alive = time.monotonic()
            temp = "?" if now["temp"] is None else f"{now['temp']:.0f}"
            print(f"health: alive, up {uptime() / 60:.0f} min, {temp} C, {describe(now['power'])}", flush=True)
        time.sleep(SAMPLE_SEC)


# --- the report ---------------------------------------------------------------------------
def routine(line: str) -> bool:
    """The lines that come every few seconds, whatever happens."""
    return (("player: " in line and " rpm" in line and "underruns" in line) or ("km/h   pedal" in line)
            or "health: alive" in line)


def entries(boot: str, *match):
    text = subprocess.run(["journalctl", "-b", boot, "-o", "json", "--no-pager", "-q",
                           "--output-fields=MESSAGE,_SYSTEMD_UNIT,SYSLOG_IDENTIFIER", *match],
                          capture_output=True, text=True, errors="replace").stdout
    for line in text.splitlines():
        try:
            e = json.loads(line)
        except ValueError:
            continue
        if isinstance(e.get("MESSAGE"), str):
            yield int(e["__MONOTONIC_TIMESTAMP"]) / 1e6, int(e["__REALTIME_TIMESTAMP"]) / 1e6, e["MESSAGE"]


def report(boots: int = 6, lines: int = 40):
    listed = [(int(i), boot) for i, boot in
              re.findall(r"^\s*(-?\d+)\s+([0-9a-f]{32})\b", _run("journalctl", "--list-boots", "--no-pager"), re.M)]
    listed.sort()
    if len(listed) < 2:
        print("Only this start is on record. Earlier ones are kept once install_service.sh has turned that on.\n")
    for index, boot in listed[-boots:]:
        ours = list(entries(boot, "-u", ENGINE, "-u", BLE, "-u", HEALTH))
        kernel = [e for e in entries(boot, "-k") if any(w in e[2].lower() for w in
                  ("voltage", "usb disconnect", "i/o error", "ext4-fs error", "mmc0: timeout", "out of memory", "over-current"))]
        end = list(entries(boot, "-n", "40"))
        last = max([e[0] for e in end + ours] or [0])
        clean = any("Journal stopped" in e[2] or "Shutting down" in e[2] or "Reached target" in e[2]
                    and ("Reboot" in e[2] or "Power" in e[2]) for e in end)
        when = time.strftime("%a %d %b %H:%M", time.localtime(end[-1][1])) if end else "?"
        now = index == 0
        print(f"=== start {index}: ran {last / 60:.0f} min, " + ("still running" if now else
              f"until about {when}, {'shut down normally' if clean else 'ENDED SUDDENLY (power cut or crash)'}"))
        low = sum("ndervoltage" in e[2] or "nder-voltage" in e[2] for e in kernel)
        live = any("first live" in e[2] for e in ours)
        print(f"    car data: {'yes' if live else 'NEVER ARRIVED'};  low-voltage warnings: {low};  "
              f"other USB / SD card trouble: {len(kernel) - low}")
        shown, repeat = [], 0
        for t, _, msg in sorted([e for e in ours if not routine(e[2])] + kernel):
            if shown and shown[-1][1] == msg:
                repeat += 1
                shown[-1][2] = repeat
                continue
            repeat = 0
            shown.append([t, msg, 0])
        if len(shown) > lines:
            half = lines // 2
            shown = shown[:half] + [[None, f"... {len(shown) - lines} lines left out ...", 0]] + shown[-half:]
        for t, msg, n in shown:
            stamp = " " * 9 if t is None else f"{int(t) // 60:5d}:{int(t) % 60:02d} "
            print(f"   {stamp} {msg[:200]}" + (f"  (x{n + 1})" if n else ""))
        print()


if __name__ == "__main__":
    if sys.argv[1:2] == ["watch"]:
        watch()
    elif sys.argv[1:2] == ["report"]:
        report(int(sys.argv[2]) if len(sys.argv) > 2 else 6)
    else:
        print(__doc__)
