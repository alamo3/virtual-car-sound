"""Asking the car things by hand, through the adapter the engine is already using.

The adapter takes one request at a time and belongs to the reader (obd.IoniqReader), so a query
waits its turn there: at most one between two pedal reads, and the sound carries on. Used by the
engine for the remote (ble_control.py "obd ...") and by remote.py with the adapter plugged in locally.

Reading only. The services that change something (sessions, routines, writes, clearing faults) are
refused here, on the side that holds the adapter, and so is anything to the brakes, steering, airbags
and driver assistance: just probing the ABS once lit a warning lamp on this car.
"""
from __future__ import annotations

import time

import obd

READ_SERVICES = {
    0x01: "live data", 0x02: "freeze frame", 0x03: "stored faults", 0x07: "pending faults",
    0x09: "vehicle info", 0x0A: "permanent faults", 0x19: "fault details",
    0x21: "read local id", 0x22: "read data id",
}
BROADCAST = 0x7DF
BROADCAST_SERVICES = {0x01, 0x09}
# ABS 7D1, airbag 7D2, steering 7D4, radar 7D0, ADAS 730: whole groups, neighbours included
SAFETY = set(range(0x7D0, 0x7D8)) | set(range(0x730, 0x738))
# questions for the adapter itself: they send nothing to the car
ADAPTER = {"ATRV": "battery voltage", "ATI": "adapter version", "STI": "adapter chip", "ATDP": "protocol"}
MODULES = {
    0x7E2: "drive control (VCU)", 0x7E3: "motor inverter", 0x7E4: "battery (BMS)", 0x7E5: "module 7E5",
    0x7B3: "climate", 0x7A0: "body control", 0x770: "gateway / lights", 0x7C6: "dashboard",
}
TIMEOUT_SEC = 1.0
REFUSALS = {
    0x10: "refused", 0x11: "service not supported", 0x12: "not supported", 0x13: "wrong length",
    0x14: "reply too long", 0x21: "busy", 0x22: "not under these conditions", 0x31: "no such id",
    0x33: "locked (needs security access)", 0x7E: "not in this session", 0x7F: "service not in this session",
}


def check(hdr: str, cmd: str) -> tuple[int | None, str]:
    """(module address, or None for the adapter; the request), or ValueError saying why not."""
    hdr, cmd = hdr.strip().upper(), "".join(cmd.split()).upper()
    if hdr == "AT":
        if cmd not in ADAPTER:
            raise ValueError(f"adapter commands: {', '.join(ADAPTER)}")
        return None, cmd
    try:
        h, data = int(hdr, 16), bytes.fromhex(cmd)
    except ValueError:
        raise ValueError("needs a module such as 7E4 and whole hex bytes such as 220101") from None
    if not data or len(data) > 7:
        raise ValueError("a request is 1 to 7 bytes")
    if data[0] not in READ_SERVICES:
        raise ValueError(f"service {data[0]:02X} isn't a read, so it isn't sent")
    if h == BROADCAST:
        if data[0] not in BROADCAST_SERVICES:
            raise ValueError("only 01 and 09 may go to every module at once")
    elif h in SAFETY:
        raise ValueError(f"{h:03X} is a safety module: never queried")
    elif not 0x700 <= h <= 0x7EF or h & 8:
        raise ValueError(f"{h:03X} isn't a module's request address (700-7E7, last digit 0-7)")
    return h, data.hex().upper()


def query(elm: obd.Elm327, hdr: int | None, cmd: str) -> dict:
    """One checked request: {"hdr", "cmd", "ms", "hex"}, or "err" (or "text", from the adapter)."""
    out = {"hdr": "AT" if hdr is None else f"{hdr:03X}", "cmd": cmd}
    if hdr is None:
        t = time.perf_counter()
        out["text"] = " ".join(elm._transact(cmd, timeout=TIMEOUT_SEC)) or "no answer"
        out["ms"] = round((time.perf_counter() - t) * 1000, 1)
        return out
    if elm._mode22_ctx != hdr:                # as read_mode22: the reader's next read sets its own back
        elm._mode22_ctx = None
        elm.at(f"SH {hdr:03X}")
        elm.at("AR" if hdr == BROADCAST else f"CRA {hdr + 8:03X}")
        elm._mode22_ctx = hdr
    positive = f"{int(cmd[:2], 16) + 0x40:02X}"
    done = None if hdr == BROADCAST else (lambda buf: obd.did_reply_complete(buf, positive.encode()))
    t = time.perf_counter()
    lines = elm._transact(cmd, timeout=TIMEOUT_SEC, done=done)
    out["ms"] = round((time.perf_counter() - t) * 1000, 1)
    out.update(parse(lines, positive))
    return out


def parse(lines: list[str], positive: str) -> dict:
    """The adapter's lines -> {"hex": the whole reply} or {"err": why there is none}."""
    data, declared = "", 0
    for ln in lines:
        if ln.startswith("7F") and len(ln) >= 6:
            code = int(ln[4:6], 16)
            if code == 0x78:                  # "wait": the answer follows
                continue
            return {"err": REFUSALS.get(code, f"refused ({code:02X})")}
        if ln in obd.ELM_ERRORS:
            if data:
                break                         # e.g. STOPPED, after the wait was cut short
            return {"err": "no answer" if ln == "NODATA" else f"adapter: {ln}"}
        if not data and len(ln) == 3:
            try:
                declared = int(ln, 16)
                continue
            except ValueError:
                pass
        body = ln.split(":", 1)[1] if ":" in ln else ln
        try:
            bytes.fromhex(body)
        except ValueError:
            continue
        data += body
    if declared:
        if len(data) < declared * 2:
            return {"err": f"cut short ({len(data) // 2} of {declared} bytes)"}
        data = data[:declared * 2]
    if not data.startswith(positive):
        return {"err": f"unexpected reply {data[:24]}" if data else "no answer"}
    return {"hex": data}


def ask(reader, hdr: str, cmd: str, reply):
    """Check a request and queue it on the reader; reply(dict) is called once, from its thread."""
    base = {"hdr": hdr[:4], "cmd": cmd[:24]}
    try:
        h, data = check(hdr, cmd)
    except ValueError as e:
        return reply({**base, "err": str(e)})

    def run(elm):
        if elm is None:
            return reply({**base, "err": "the adapter went away"})
        try:
            result = query(elm, h, data)
        except Exception as e:
            result = {**base, "err": f"adapter: {e}"[:120]}
        reply(result)

    if reader is None:
        reply({**base, "err": "no adapter connected"})
    elif not reader.ask(run):
        reply({**base, "err": "too many queries waiting"})


def explain(hdr: str, hexed: str) -> list[str]:
    """What's known about a reply: the signals already mapped, or readable text."""
    payload = bytes.fromhex(hexed)
    found = []
    for name, s in obd.HYUNDAI_SIGNALS.items():
        cmd = bytes.fromhex(s["cmd"])
        if f"{obd.HYUNDAI_ECUS[s['ecu']][0]:03X}" != hdr or payload[:3] != bytes([cmd[0] + 0x40]) + cmd[1:]:
            continue
        v = obd.decode_hyundai(payload, s["bix"], s["length"], s["div"], signed=s.get("signed", False),
                               big_endian=s.get("big", False), skew=obd.MOTOR_SKEW if s["cmd"] == "22E001" else 0)
        if v is not None:
            found.append(f"{name.removeprefix('IONIQ5_').replace('_', ' ').lower()}: {v:g} {s['unit']}")
    if (gear := obd.gear_of(payload)) and hdr == "7E2":
        found.append(f"gear selector: {gear}")
    text = payload[3:].strip(b"\x00\xaa\xff ")
    if len(text) >= 4 and all(32 <= c < 127 for c in text):
        found.append(f"text: {text.decode('ascii')}")
    return found
