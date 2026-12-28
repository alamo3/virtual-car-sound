#!/usr/bin/env python3
"""The Pi's end of remote.py over Wi-Fi: started through SSH, so nothing new listens on the network.

    ssh omar@PI 'cd virtual-car-sound && .venv/bin/python remote_relay.py'      (remote.py does this)

Commands come in on stdin, a line each, and go to the engine; what the engine sends the Bluetooth
service comes out on stdout as "<kind> <base64>" lines, and its log with it. No tkinter needed here.
"""
from __future__ import annotations

import base64
import json
import os
import queue
import socket
import subprocess
import sys
import threading
import time

import ble_control as bc

SILENT_SEC = 3.0            # nothing from the engine this long: it's stopped or restarting


class LocalLink:
    """An engine on this computer: puts what it sends on `events` as (kind, data)."""
    KINDS = {b"T": "telemetry", b"S": "status", b"O": "obd", b"V": "voices"}

    def __init__(self, events: queue.Queue):
        self.events = events
        self.path = f"{bc.REMOTE_SOCKETS}{os.getpid()}.sock"      # ControlBridge finds it by its name
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(self.path)
        self.sock.settimeout(0.5)
        self._closing = False
        threading.Thread(target=self._run, name="local", daemon=True).start()

    def send(self, text: str):
        try:
            self.sock.sendto(text.encode("utf-8"), bc.MAIN_SOCKET)
        except OSError:
            pass                              # not running: "disconnected" says so

    def _run(self):
        self.events.put(("link", "Waiting for the engine..."))
        live, heard = False, 0.0
        while not self._closing:
            try:
                msg = self.sock.recv(4096)
            except socket.timeout:
                if live and time.monotonic() - heard > SILENT_SEC:
                    live = False
                    self.events.put(("disconnected", None))
                continue
            except OSError:
                return
            heard = time.monotonic()
            if not live:
                live = True
                self.events.put(("connected", True))
            if msg[:1] in self.KINDS:
                self.events.put((self.KINDS[msg[:1]], msg[1:]))

    def close(self):
        self._closing = True
        self.sock.close()
        try:
            os.unlink(self.path)
        except OSError:
            pass


def follow_log(events):
    from ble_service import BLE_UNIT, ENGINE_UNIT, _tidy
    try:
        p = subprocess.Popen(["journalctl", "-u", ENGINE_UNIT, "-u", BLE_UNIT, "-f", "-n", "120", "-o", "short-iso",
                              "--no-hostname"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    except OSError:
        return
    for line in p.stdout:
        if _tidy(line):
            events.put(("log", _tidy(line).encode("utf-8")))


def main():
    events: queue.Queue = queue.Queue()
    link = LocalLink(events)
    threading.Thread(target=follow_log, args=(events,), daemon=True).start()

    def commands():
        for line in sys.stdin:
            text = line.strip()
            if text in bc.POWER:              # here, not in the engine: it may be stuck
                problem = bc.power(text)
                if problem:
                    events.put(("notice", problem))
            else:
                link.send(text)
        events.put(None)                      # the other end went away

    threading.Thread(target=commands, daemon=True).start()
    try:
        while (event := events.get()) is not None:
            kind, data = event
            raw = data if isinstance(data, bytes) else json.dumps(data).encode("utf-8")
            print(kind, base64.b64encode(raw).decode("ascii"), flush=True)
    except (BrokenPipeError, KeyboardInterrupt):
        pass
    finally:
        link.close()
        os._exit(0)                           # not waiting for journalctl or a blocked stdin


if __name__ == "__main__":
    main()
