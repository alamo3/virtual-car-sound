#!/usr/bin/env python3
"""Desktop remote for the Pi's sound engine: the sound, the EQ, and asking the car things.

    .venv/bin/python remote.py                        connects as it did last time (first: Bluetooth)
    .venv/bin/python remote.py --ssh omar@PI          over Wi-Fi, through SSH (omar@PI:folder if the
                                                      project isn't in ~/virtual-car-sound there)
    .venv/bin/python remote.py --bluetooth            over Bluetooth, as the phone app does
    .venv/bin/python remote.py --local                an engine running on this computer (testing)

Wi-Fi needs both on one network (a phone's hotspot will do in the car); set up a key once with
ssh-copy-id. Bluetooth needs no network, but if it can't find the Pi, close the phone app: a connected
phone can keep the Pi to itself.

  Sound      which sound, volume, bass / mids / treble, drive realism, a test drive, revving
  Car debug  read-only queries to the car through the OBD adapter -- the one on the Pi, between the
             engine's own reads, or one plugged into this computer:
               1. send one request, or scan a range of ids to see which ones answer
               2. select the interesting replies and Watch them: bytes that change light up
               3. Record while driving (a passenger does it), then Find matches: which bytes follow
                  the speed or the pedal (discover.py analyze)
  Log        the engine's log, live
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import collections
import itertools
import json
import queue
import random
import shlex
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

import ble_control as bc
import obd_debug
from car_data import SETTINGS_FILE, Settings
from remote_relay import LocalLink

HERE = Path(__file__).resolve().parent
BG, PANEL, CARD, LINE = "#14161b", "#1c1f26", "#232731", "#2e3340"
TEXT, MUTED, ACCENT, CHANGED = "#e7e9ee", "#8b92a3", "#5b8cff", "#ffa24a"
GOOD, BAD = "#3ddc84", "#ff6b6b"
MIX_LABELS = ("Load follows the car", "Pedal response", "Cabin", "Cruise presence", "Regen", "Level", "Detail")
PI_FOLDER = "virtual-car-sound"           # on the Pi, in the login's home folder
REMEMBERED = SETTINGS_FILE.with_name("remote.json")     # how it connected last time
REPLY_TIMEOUT_SEC = 6.0
IN_FLIGHT = 3               # queries sent ahead while scanning or watching
SEND_EVERY_MS = 80          # a dragged slider sends at most this often
HOLD_SEC = 1.5              # after a change here, the Pi's (older) status doesn't move the control back


# --- links: each puts (kind, data) on `events` -------------------------------------------
class BleLink:
    """The Pi over Bluetooth, reconnecting for as long as the window is open."""

    def __init__(self, events: queue.Queue):
        self.events = events
        self.loop = asyncio.new_event_loop()
        self.client = None
        self._out: asyncio.Queue | None = None
        self._closing = False
        self._thread = threading.Thread(target=self._run, name="ble", daemon=True)
        self._thread.start()

    def send(self, text: str):
        if self.client is not None:
            self.loop.call_soon_threadsafe(self._out.put_nowait, text)

    def close(self):
        self._closing = True
        self.loop.call_soon_threadsafe(lambda: [t.cancel() for t in asyncio.all_tasks(self.loop)])
        self._thread.join(timeout=4)

    def _run(self):
        try:
            self.loop.run_until_complete(self._main())
        except asyncio.CancelledError:
            pass

    async def _main(self):
        from bleak import BleakScanner
        while not self._closing:
            try:
                self.events.put(("link", "Looking for the Pi..."))
                device = await BleakScanner.find_device_by_filter(
                    lambda d, adv: bc.SERVICE in adv.service_uuids or bc.NAME in (d.name, adv.local_name), timeout=10)
                if device is None:
                    self.events.put(("link", "Can't find the Pi. Is it on, and the phone app closed? Still looking."))
                    continue
                await self._session(device)
            except Exception as e:
                self.events.put(("link", f"Bluetooth: {e or type(e).__name__}. Trying again."))
            await asyncio.sleep(2)

    async def _session(self, device):
        from bleak import BleakClient
        self.events.put(("link", "Connecting..."))
        gone = asyncio.Event()
        async with BleakClient(device, disconnected_callback=lambda _: gone.set()) as client:
            self._out = asyncio.Queue()
            has = {c.uuid.lower() for s in client.services for c in s.characteristics}
            for uuid, kind in ((bc.STATUS, "status"), (bc.LIST, "voice"), (bc.TELEMETRY, "telemetry"),
                               (bc.LOG, "log"), (bc.OBD, "obd")):
                if uuid in has:
                    await client.start_notify(uuid, lambda _, data, k=kind: self.events.put((k, bytes(data))))
            self.client = client
            self.events.put(("connected", bc.OBD in has))
            for text in ("voices", "logs"):
                self._out.put_nowait(text)
            try:
                while not gone.is_set():
                    try:
                        text = await asyncio.wait_for(self._out.get(), 0.5)
                    except asyncio.TimeoutError:
                        continue
                    await client.write_gatt_char(bc.COMMAND, text.encode("utf-8"), response=True)
            finally:
                self.client = None
                self.events.put(("disconnected", None))


class SshLink:
    """The Pi over Wi-Fi: remote_relay.py run there through SSH, with your usual SSH login."""

    def __init__(self, events: queue.Queue, where: str):
        self.events, self.where = events, where
        self.proc = None
        self._closing = False
        threading.Thread(target=self._run, name="ssh", daemon=True).start()

    def send(self, text: str):
        try:
            self.proc.stdin.write(text + "\n")
            self.proc.stdin.flush()
        except (AttributeError, OSError, ValueError):
            pass                              # not connected: the window says so

    def _run(self):
        host, _, folder = self.where.partition(":")
        folder = shlex.quote(folder or PI_FOLDER)
        while not self._closing:
            self.events.put(("link", f"Connecting to {host}..."))
            self.proc = subprocess.Popen(
                ["ssh", "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=3", "-o", "ServerAliveCountMax=2", "--", host,
                 f"cd {folder} && exec .venv/bin/python remote_relay.py"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if self._closing:
                self.proc.terminate()
            errors = collections.deque(maxlen=20)
            drain = threading.Thread(target=lambda p=self.proc: errors.extend(p.stderr), daemon=True)
            drain.start()
            for line in self.proc.stdout:
                kind, _, data = line.strip().partition(" ")
                try:
                    raw = base64.b64decode(data)
                    self.events.put((kind, json.loads(raw) if kind in ("link", "connected", "disconnected") else raw))
                except ValueError:
                    pass                      # something else printed by the login
            self.proc.wait()
            drain.join(1)
            if self._closing:
                return
            why = " ".join(e.strip() for e in errors)
            self.events.put(("disconnected", None))
            if "remote_relay.py" in why:
                why = "its software is older than this app; update it"
            elif "Permission denied" in why:  # asking again and again would only lock the login
                self.events.put(("link", f"{host} refused the login. Run  ssh-copy-id {host}  once, then connect again."))
                return
            self.events.put(("link", f"{host}: {why[-160:] or 'the connection closed'}. Trying again."))
            time.sleep(4)

    def close(self):
        self._closing = True
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()


class UsbCar:
    """The OBD adapter plugged into this computer: the engine's own reader, used directly."""

    def __init__(self, put):
        import car_data
        self.put = put
        self.link = car_data.CarLink(log=lambda m: put(("log", m.encode()))).start()

    def query(self, ident: str, hdr: str, cmd: str):
        obd_debug.ask(self.link.reader, hdr, cmd, lambda r: self.put(("reply", (ident, r))))

    def now(self):
        r = self.link.reader
        return (r.speed, r.pedal) if r and r.fresh and r.speed is not None else None

    def close(self):
        self.link.stop()


# --- widgets ------------------------------------------------------------------------------
class Slider(tk.Frame):
    """A labelled slider. command(value) while it's dragged; double-click puts it back to `home`."""

    def __init__(self, parent, label, lo, hi, home, command, fmt="{:.0%}", step=0.01, on_release=None):
        super().__init__(parent, bg=CARD)
        self.lo, self.hi, self.home, self.command, self.fmt, self.step = lo, hi, home, command, fmt, step
        self.on_release, self.value, self.touched, self._job = on_release, home, 0.0, None
        top = tk.Frame(self, bg=CARD)
        top.pack(fill="x")
        tk.Label(top, text=label, bg=CARD, fg=TEXT).pack(side="left")
        self.readout = tk.Label(top, bg=CARD, fg=MUTED)
        self.readout.pack(side="right")
        self.canvas = tk.Canvas(self, height=22, width=220, bg=CARD, highlightthickness=1,
                                highlightbackground=CARD, highlightcolor=ACCENT, cursor="hand2", takefocus=1)
        self.canvas.pack(fill="x")
        c = self.canvas
        c.bind("<Configure>", lambda _: self._draw())
        c.bind("<Button-1>", self._drag)
        c.bind("<B1-Motion>", self._drag)
        c.bind("<ButtonRelease-1>", lambda _: self.on_release and self.on_release())
        c.bind("<Double-Button-1>", lambda _: self._change(self.home))
        for key, d in (("<Left>", -1), ("<Down>", -1), ("<Right>", 1), ("<Up>", 1)):
            c.bind(key, lambda _, d=d: self._change(self.value + d * max(self.step, (self.hi - self.lo) / 50)))
        self._draw()

    def _drag(self, ev):
        self.canvas.focus_set()
        w = self.canvas.winfo_width() - 20
        self._change(self.lo + (ev.x - 10) / max(1, w) * (self.hi - self.lo))

    def _change(self, v):
        v = round(min(self.hi, max(self.lo, v)) / self.step) * self.step
        self.touched = time.monotonic()
        if abs(v - self.value) < 1e-9:
            return
        self.value = v
        self._draw()
        if self._job is None:                  # the latest value goes out, not every step on the way
            self._job = self.after(SEND_EVERY_MS, self._fire)

    def _fire(self):
        self._job = None
        self.command(self.value)

    def cancel(self):
        if self._job is not None:
            self.after_cancel(self._job)
            self._job = None

    def show(self, v):
        """The Pi's value, unless it's being changed here."""
        if self._job is None and time.monotonic() - self.touched > HOLD_SEC and abs(v - self.value) > 1e-9:
            self.value = v
            self._draw()

    def _draw(self):
        c, w = self.canvas, max(40, self.canvas.winfo_width())
        x = lambda v: 10 + (v - self.lo) / (self.hi - self.lo) * (w - 20)
        origin = max(self.lo, 0) if self.lo >= 0 else 0
        c.delete("all")
        c.create_line(10, 11, w - 10, 11, fill=LINE, width=4, capstyle="round")
        c.create_line(x(origin), 11, x(self.value), 11, fill=ACCENT, width=4)
        if self.lo < 0:
            c.create_line(x(0), 4, x(0), 18, fill=MUTED)
        c.create_oval(x(self.value) - 7, 4, x(self.value) + 7, 18, fill="white", outline=ACCENT, width=2)
        self.readout.config(text=self.fmt.format(self.value + 0.0))


class Toggle(ttk.Checkbutton):
    def __init__(self, parent, text, command):
        self.var = tk.BooleanVar()
        self.touched = 0.0
        super().__init__(parent, text=text, variable=self.var, command=self._clicked)
        self._cmd = command

    def _clicked(self):
        self.touched = time.monotonic()
        self._cmd(self.var.get())

    def show(self, on):
        if time.monotonic() - self.touched > HOLD_SEC:
            self.var.set(bool(on))


def style(root):
    s = ttk.Style(root)
    s.theme_use("clam")
    s.configure(".", background=BG, foreground=TEXT, fieldbackground=PANEL, bordercolor=LINE, lightcolor=LINE,
                darkcolor=LINE, troughcolor=PANEL, arrowcolor=TEXT, insertcolor=TEXT)
    s.configure("TNotebook", background=BG, borderwidth=0)
    s.configure("TNotebook.Tab", background=PANEL, foreground=MUTED, padding=(16, 7))
    s.map("TNotebook.Tab", background=[("selected", CARD)], foreground=[("selected", TEXT)])
    s.configure("TButton", background=LINE, padding=(12, 5))
    s.map("TButton", background=[("disabled", PANEL), ("active", "#3a4152")], foreground=[("disabled", MUTED)])
    s.configure("TCheckbutton", background=CARD, indicatorbackground=PANEL, indicatorforeground=ACCENT)
    s.map("TCheckbutton", background=[("active", CARD)], foreground=[("disabled", MUTED)])
    s.configure("TScrollbar", background=LINE, gripcount=0)
    s.map("TScrollbar", background=[("disabled", PANEL), ("active", "#3a4152")])
    s.configure("TCombobox", background=LINE)
    s.map("TCombobox", fieldbackground=[("readonly", PANEL)], foreground=[("readonly", TEXT)],
          selectbackground=[("readonly", PANEL)], selectforeground=[("readonly", TEXT)])
    s.configure("Treeview", background=PANEL, fieldbackground=PANEL, foreground=TEXT, borderwidth=0, rowheight=24)
    s.configure("Treeview.Heading", background=CARD, foreground=MUTED, relief="flat")
    s.map("Treeview", background=[("selected", "#33436b")], foreground=[("selected", TEXT)])
    root.option_add("*TCombobox*Listbox.background", PANEL)
    root.option_add("*TCombobox*Listbox.foreground", TEXT)


def card(parent, title):
    f = tk.Frame(parent, bg=CARD, padx=14, pady=10)
    tk.Label(f, text=title, bg=CARD, fg=TEXT, font=("TkDefaultFont", 11, "bold")).pack(anchor="w", pady=(0, 6))
    return f


# --- the car tab --------------------------------------------------------------------------
class CarTab(tk.Frame):
    PRESETS = (("Battery block", "7E4", "220101"), ("Pedal + speed", "7E2", "22F449F40D"),
               ("Drive control", "7E2", "22E004"), ("Motor block", "7E3", "22E001"),
               ("Climate", "7B3", "220100"), ("12 V at the port", "AT", "ATRV"), ("Adapter version", "AT", "ATI"))
    SCAN_MAX = 4096

    def __init__(self, parent, app):
        super().__init__(parent, bg=BG, padx=10, pady=10)
        self.app = app
        self.usb: UsbCar | None = None
        self.ids = itertools.count(random.randrange(1, 10 ** 8) * 100)     # not another remote's ids
        self.waiting: dict[str, tuple[float, str, str]] = {}      # id -> (sent at, module, request)
        self.pieces: dict[str, dict[int, str]] = {}
        self.job = None                         # an iterator of (module, request) to work through
        self.job_name, self.job_total, self.job_done, self.job_hits = "", 0, 0, 0
        self.last: dict[tuple[str, str], dict] = {}
        self.changed: dict[tuple[str, str], set[int]] = collections.defaultdict(set)
        self.file = None
        self.file_t0 = 0.0
        self.speed_pedal = None                 # from the Pi's telemetry
        self._ref_at = 0.0
        self._build()
        self.after(50, self._tick)

    def _build(self):
        ask = card(self, "Ask the car (reading only)")
        ask.pack(fill="x")
        row = tk.Frame(ask, bg=CARD)
        row.pack(fill="x")
        self.source = ttk.Combobox(row, state="readonly", width=30, values=(
            "Adapter on the Pi", "Adapter on this computer (USB)"))
        self.source.current(0)
        self.source.bind("<<ComboboxSelected>>", lambda _: self._switch())
        self.source.pack(side="left")
        self.module = ttk.Combobox(row, width=26, values=[f"{h:03X}  {n}" for h, n in obd_debug.MODULES.items()])
        self.module.set("7E4  " + obd_debug.MODULES[0x7E4])
        self.module.pack(side="left", padx=8)
        self.request = ttk.Entry(row, width=18, font="TkFixedFont")
        self.request.insert(0, "220101")
        self.request.bind("<Return>", lambda _: self._send_one())
        self.request.pack(side="left")
        ttk.Button(row, text="Send", command=self._send_one).pack(side="left", padx=8)
        preset = ttk.Combobox(row, state="readonly", width=18, values=[p[0] for p in self.PRESETS])
        preset.set("Known requests")
        preset.bind("<<ComboboxSelected>>", lambda _: self._preset(self.PRESETS[preset.current()]))
        preset.pack(side="right")

        row = tk.Frame(ask, bg=CARD)
        row.pack(fill="x", pady=(8, 0))
        tk.Label(row, text="Scan this module's ids from", bg=CARD, fg=TEXT).pack(side="left")
        self.first, self.final = (ttk.Entry(row, width=6, font="TkFixedFont") for _ in range(2))
        self.first.insert(0, "E000")
        self.final.insert(0, "E01F")
        self.first.pack(side="left", padx=6)
        tk.Label(row, text="to", bg=CARD, fg=TEXT).pack(side="left")
        self.final.pack(side="left", padx=6)
        ttk.Button(row, text="Scan", command=self._scan).pack(side="left", padx=(2, 8))
        self.watch_btn = ttk.Button(row, text="Watch selected", command=self._watch)
        self.watch_btn.pack(side="left")
        self.stop_btn = ttk.Button(row, text="Stop", command=self.stop, state="disabled")
        self.stop_btn.pack(side="left", padx=8)
        self.match_btn = ttk.Button(row, text="Find matches...", command=self._matches)
        self.match_btn.pack(side="right")
        self.rec_btn = ttk.Button(row, text="Record...", command=self._record)
        self.rec_btn.pack(side="right", padx=8)
        self.note = tk.Label(ask, bg=CARD, fg=MUTED, anchor="w", justify="left", wraplength=900,
                             text="Each query waits between the engine's own reads, so scanning slows the pedal a little.")
        self.note.pack(fill="x", pady=(8, 0))

        body = tk.Frame(self, bg=BG)
        body.pack(fill="both", expand=True, pady=(10, 0))
        cols = (("module", 80), ("request", 130), ("ms", 60), ("size", 55), ("reply", 520))
        self.table = ttk.Treeview(body, columns=[c for c, _ in cols], show="headings", height=9)
        for c, w in cols:
            self.table.heading(c, text={"ms": "ms", "size": "Bytes"}.get(c, c.capitalize()))
            self.table.column(c, width=w, stretch=c == "reply", anchor="w")
        self.table.tag_configure("err", foreground=MUTED)
        bar = ttk.Scrollbar(body, command=self.table.yview)
        self.table.configure(yscrollcommand=bar.set)
        bar.pack(side="right", fill="y")
        self.table.pack(fill="both", expand=True)
        self.table.bind("<<TreeviewSelect>>", lambda _: self._detail())
        self.detail = tk.Text(self, height=9, bg=PANEL, fg=TEXT, relief="flat", font="TkFixedFont", padx=10, pady=8,
                              wrap="word", state="disabled")
        self.detail.tag_configure("changed", foreground=CHANGED)
        self.detail.tag_configure("muted", foreground=MUTED)
        self.detail.pack(fill="x", pady=(10, 0))

    # sending
    def say(self, text, bad=False):
        self.note.config(text=text, fg=BAD if bad else MUTED)

    def _preset(self, p):
        self.module.set(f"{p[1]}  {obd_debug.MODULES[int(p[1], 16)]}" if p[1] != "AT" else "AT  the adapter")
        self.request.delete(0, "end")
        self.request.insert(0, p[2])
        self._send_one()

    def _hdr(self):
        return (self.module.get().split() or [""])[0].upper()

    def _ready(self) -> bool:
        if self.usb is None and not self.app.connected:
            self.say("Not connected to the Pi.", bad=True)
        elif self.usb is None and not self.app.can_query:
            self.say("The Pi's software is older than this app and can't do queries yet: update it.", bad=True)
        else:
            return True
        return False

    def _query(self, hdr, cmd):
        ident = str(next(self.ids))
        self.waiting[ident] = (time.monotonic(), hdr, cmd)
        if self.usb is not None:
            self.usb.query(ident, hdr, cmd)
        else:
            self.app.send(f"obd {ident} {hdr} {cmd}")

    def _send_one(self):
        if not self._ready():
            return
        try:
            h, cmd = obd_debug.check(self._hdr(), self.request.get())
        except ValueError as e:
            return self.say(f"Not sent: {e}.", bad=True)
        self.say(f"Asked {self._hdr()} for {cmd}.")
        self._query("AT" if h is None else f"{h:03X}", cmd)

    def _start(self, name, requests, total):
        self.stop()
        self.job, self.job_name, self.job_total = iter(requests), name, total
        self.job_done = self.job_hits = 0
        self.stop_btn.config(state="normal")

    def _scan(self):
        if not self._ready():
            return
        try:
            a, b = int(self.first.get(), 16), int(self.final.get(), 16)
            if not 0 <= a <= b <= 0xFFFF:
                raise ValueError("the ids go from low to high, 0000 to FFFF")
            if b - a >= self.SCAN_MAX:
                raise ValueError(f"at most {self.SCAN_MAX} ids at a time")
            h, _ = obd_debug.check(self._hdr(), "220000")
            if h is None:
                raise ValueError("choose a module of the car")
        except ValueError as e:
            return self.say(f"Not scanned: {e}.", bad=True)
        self._start("Scan", ((f"{h:03X}", f"22{i:04X}") for i in range(a, b + 1)), b - a + 1)

    def _watch(self):
        rows = [tuple(i.split("|")) for i in self.table.selection()]
        if not rows:
            return self.say("Select one or more replies below first (Ctrl-click for several).", bad=True)
        if self._ready():
            for key in rows:
                self.changed[key].clear()
            self._start("Watching", itertools.cycle(rows), 0)

    def stop(self):
        if self.job is not None:
            self.say(f"{self.job_name} stopped after {self.job_done} queries.")
        self.job = None
        self.waiting.clear()
        self.pieces.clear()
        self.stop_btn.config(state="disabled")

    def _tick(self):
        now = time.monotonic()
        for ident, (t, hdr, cmd) in list(self.waiting.items()):
            if now - t > REPLY_TIMEOUT_SEC:
                self.reply(ident, {"err": "no reply from the engine"})
        while self.job is not None and len(self.waiting) < IN_FLIGHT:
            try:
                self._query(*next(self.job))
            except StopIteration:
                if not self.waiting:
                    self.say(f"Scan done: {self.job_hits} of {self.job_total} ids answered.")
                    self.job = None
                    self.stop_btn.config(state="disabled")
                break
        if self.file:
            at = self.usb.now() if self.usb else self.speed_pedal
            if at and now - self._ref_at >= 0.03:
                self._ref_at = now
                self._write({"ref": {"IONIQ5_VSS_HD": at[0], "IONIQ5_ACCELERATOR_PEDAL_POSITION": at[1]}})
        self.after(30, self._tick)

    # replies
    def piece(self, data: bytes):
        """A notification "<id> <piece> <pieces> <text>": whole again, it's a reply."""
        ident, i, n, text = data.decode("ascii").split(" ", 3)
        if ident not in self.waiting:
            return                              # another remote's, or one given up on
        got = self.pieces.setdefault(ident, {})
        got[int(i)] = text
        if len(got) == int(n):
            del self.pieces[ident]
            self.reply(ident, json.loads("".join(got[k] for k in range(int(n)))))

    def reply(self, ident: str, r: dict):
        asked = self.waiting.pop(ident, None)
        self.pieces.pop(ident, None)
        if asked is None:
            return
        _, hdr, cmd = asked
        key, scanning = (hdr, cmd), self.job is not None and self.job_total
        good = "hex" in r or "text" in r
        self.job_done += 1
        self.job_hits += good
        if self.job is not None:
            of = f" of {self.job_total}" if self.job_total else ""
            self.say(f"{self.job_name}: {self.job_done}{of}" + (f", {self.job_hits} answered" if scanning else " replies"))
        elif not good:
            self.say(f"{hdr} {cmd}: {r.get('err')}.", bad=True)
        if self.file and "hex" in r and cmd.startswith("22"):
            self._write({"hdr": hdr, "did": cmd[2:], "ms": r["ms"], "hex": r["hex"]})
        if scanning and not good:
            return                              # ids that don't answer aren't worth a row
        old = self.last.get(key, {}).get("hex", "")
        new = r.get("hex", "")
        if old and len(old) == len(new):
            self.changed[key] |= {i // 2 for i in range(0, len(new), 2) if new[i:i + 2] != old[i:i + 2]}
        if new or key not in self.last:
            self.last[key] = r
        row = "|".join(key)
        shown = " ".join(new[i:i + 2] for i in range(0, len(new), 2)) or r.get("text") or r.get("err", "")
        values = (hdr, cmd, f"{r['ms']:.0f}" if "ms" in r else "", len(new) // 2 or "", shown)
        if self.table.exists(row):
            self.table.item(row, values=values, tags=() if good else ("err",))
        else:
            self.table.insert("", "end", iid=row, values=values, tags=() if good else ("err",))
            if self.job is None:
                self.table.selection_set(row)
                self.table.see(row)
        if row in self.table.selection():
            self._detail()

    def _detail(self):
        chosen = self.table.selection()
        t = self.detail
        t.config(state="normal")
        t.delete("1.0", "end")
        if chosen:
            key = tuple(chosen[0].split("|"))
            r = self.last.get(key, {})
            data = bytes.fromhex(r.get("hex", ""))
            skip = 3 if key[1].startswith("22") else 1        # the echo of the request
            for start in range(skip, len(data), 16):          # numbered as discover.py numbers them
                t.insert("end", f"b{start - skip:<4}", "muted")
                for i in range(start, min(len(data), start + 16)):
                    t.insert("end", f" {data[i]:02X}", "changed" if i in self.changed[key] else "")
                t.insert("end", "\n")
            for line in obd_debug.explain(key[0], r["hex"]) if data else [r.get("text") or r.get("err", "")]:
                t.insert("end", line + "\n")
            if self.changed[key]:
                t.insert("end", "Orange: changed since you started watching.\n", "muted")
        t.config(state="disabled")

    # recording
    def _write(self, entry):
        self.file.write(json.dumps({"t": time.monotonic() - self.file_t0, **entry}) + "\n")

    def _record(self):
        if self.file:
            name = self.file.name
            self.file.close()
            self.file = None
            self.rec_btn.config(text="Record...")
            return self.say(f"Recorded to {name}.")
        path = filedialog.asksaveasfilename(parent=self, defaultextension=".jsonl", initialdir=HERE,
                                            initialfile=time.strftime("car-%Y%m%d-%H%M.jsonl"))
        if path:
            self.file, self.file_t0 = open(path, "w"), time.monotonic()
            self.rec_btn.config(text="Stop recording")
            self.say("Recording. Watch some replies and drive: speed up, slow down, vary the pedal.")

    def _matches(self):
        path = filedialog.askopenfilename(parent=self, initialdir=HERE, filetypes=[("Recordings", "*.jsonl")])
        if not path:
            return
        self.say("Looking for bytes that follow the speed or the pedal...")
        self.match_btn.config(state="disabled")

        def work():
            p = subprocess.run([sys.executable, str(HERE / "discover.py"), "analyze", path], capture_output=True, text=True)
            self.app.events.put(("matches", p.stdout if p.returncode == 0 else
                                 "Couldn't read that recording:\n" + p.stderr[-600:]))
        threading.Thread(target=work, daemon=True).start()

    def show_matches(self, text):
        self.match_btn.config(state="normal")
        self.say("Matches are below.")
        w = tk.Toplevel(self, bg=BG)
        w.title("Bytes that follow the speed or the pedal")
        t = tk.Text(w, bg=PANEL, fg=TEXT, relief="flat", font="TkFixedFont", padx=12, pady=10, width=100, height=36)
        t.insert("1.0", text)
        t.config(state="disabled")
        t.pack(fill="both", expand=True, padx=10, pady=10)

    def _switch(self):
        self.stop()
        if self.usb:
            threading.Thread(target=self.usb.close, daemon=True).start()
            self.usb = None
        if self.source.current() == 1:
            self.usb = UsbCar(lambda e: self.app.events.put(e))
            self.say("Using the adapter plugged into this computer. Problems with it show in the Log tab.")
        else:
            self.say("Using the adapter on the Pi.")

    def close(self):
        if self.file:
            self.file.close()
        if self.usb:
            self.usb.close()


# --- the window ---------------------------------------------------------------------------
class App:
    def __init__(self, root, make_link):
        self.root = root
        self.events: queue.Queue = queue.Queue()
        self.connected = self.can_query = False
        self.voices: list[str] = []
        self._incoming: list[str] = []
        self.voice_touched = 0.0
        self.notice, self.notice_until = "", 0.0
        root.title("Virtual Car Sound")
        root.configure(bg=BG)
        root.geometry("1040x790")
        root.minsize(900, 750)
        style(root)
        self._build()
        self.link, self.where = make_link(self.events), getattr(make_link, "where", None)
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.after(20, self._pump)

    def send(self, text):
        self.link.send(text)

    def _build(self):
        head = tk.Frame(self.root, bg=BG, padx=12, pady=10)
        head.pack(fill="x")
        self.dot = tk.Label(head, text="●", bg=BG, fg=MUTED)
        self.dot.pack(side="left")
        self.power = [ttk.Button(head, text=t, state="disabled", command=lambda w=w: self._power(w))
                      for t, w in (("Restart engine", "restart"), ("Reboot Pi", "reboot"))]
        for b in self.power:
            b.pack(side="right", padx=(10, 0))
        ttk.Button(head, text="Connection...", command=self._choose_link).pack(side="right")
        self.state = tk.Label(head, bg=BG, fg=TEXT, anchor="w")       # last, so a long one gives way to the buttons
        self.state.pack(side="left", padx=6, fill="x", expand=True)
        self.live = tk.Label(self.root, bg=BG, fg=MUTED, font="TkFixedFont", anchor="w", padx=14)
        self.live.pack(fill="x", pady=(0, 8))
        self.message = tk.Label(self.root, bg=BG, fg=CHANGED, anchor="w", padx=14, wraplength=980, justify="left")
        self.tabs = ttk.Notebook(self.root)
        self.tabs.pack(fill="both", expand=True, padx=10, pady=(0, 10))
        sound = tk.Frame(self.tabs, bg=BG, padx=10, pady=10)
        self.tabs.add(sound, text="Sound")
        self.car = CarTab(self.tabs, self)
        self.tabs.add(self.car, text="Car debug")
        logs = tk.Frame(self.tabs, bg=BG, padx=10, pady=10)
        self.tabs.add(logs, text="Log")
        self.log = tk.Text(logs, bg=PANEL, fg=TEXT, relief="flat", font="TkFixedFont", padx=10, pady=8, state="disabled")
        self.log.pack(fill="both", expand=True)

        left, right = tk.Frame(sound, bg=BG), tk.Frame(sound, bg=BG)
        left.pack(side="left", fill="both", expand=True, padx=(0, 10))
        right.pack(side="left", fill="both", expand=True)

        c = card(left, "Sound")
        c.pack(fill="both", expand=True)
        box = tk.Frame(c, bg=CARD)
        box.pack(fill="both", expand=True)
        self.list = tk.Listbox(box, bg=PANEL, fg=TEXT, selectbackground="#33436b", selectforeground=TEXT, relief="flat",
                               highlightthickness=0, activestyle="none", exportselection=False, height=8)
        bar = ttk.Scrollbar(box, command=self.list.yview)
        self.list.configure(yscrollcommand=bar.set)
        bar.pack(side="right", fill="y")
        self.list.pack(fill="both", expand=True)
        self.list.bind("<<ListboxSelect>>", lambda _: self._pick())
        self.volume = Slider(c, "Volume", 0, 1, 1, lambda v: self.send(f"volume {v:.2f}"))
        self.volume.pack(fill="x", pady=(10, 0))

        c = card(left, "Try it parked")
        c.pack(fill="x", pady=(10, 0))
        row = tk.Frame(c, bg=CARD)
        row.pack(fill="x")
        ttk.Button(row, text="Start test drive", command=lambda: self.send("testdrive start")).pack(side="left")
        ttk.Button(row, text="Stop", command=lambda: self.send("testdrive stop")).pack(side="left", padx=8)
        self.rev = Slider(c, "Rev (let go to stop)", 0, 1, 0, lambda v: self.send(f"rev {v:.2f}"), on_release=self._rev_off)
        self.rev.pack(fill="x", pady=(8, 0))

        c = card(right, "EQ")
        c.pack(fill="x")
        self.eq = []
        for key, name in zip(bc.EQ_KEYS, ("Bass", "Mids", "Treble")):
            s = Slider(c, name, -bc.EQ_MAX_DB, bc.EQ_MAX_DB, 0, lambda v, k=key: self.send(f"set {k} {v:.1f}"),
                       fmt="{:+.1f} dB", step=0.5)
            s.pack(fill="x", pady=(0, 4))
            self.eq.append(s)
        ttk.Button(c, text="Flat", command=lambda: [s._change(0) for s in self.eq]).pack(anchor="w", pady=(4, 0))

        c = card(right, "Drive realism")
        c.pack(fill="x", pady=(10, 0))
        self.realism = Toggle(c, "On", lambda on: self.send(f"set realism {int(on)}"))
        self.realism.pack(anchor="w")
        self.mix = []
        grid = tk.Frame(c, bg=CARD)
        grid.pack(fill="x")
        grid.columnconfigure((0, 1), weight=1, uniform="mix")
        for i, (key, name) in enumerate(zip(bc.MIX_KEYS, MIX_LABELS)):
            s = Slider(grid, name, 0, 1, getattr(Settings, key), lambda v, k=key: self.send(f"set {k} {v:.2f}"))
            s.grid(row=i // 2, column=i % 2, sticky="ew", padx=(0, 8) if i % 2 == 0 else (8, 0), pady=(0, 4))
            self.mix.append(s)
        switches = tk.Frame(grid, bg=CARD)
        switches.grid(row=3, column=1, sticky="w", padx=(8, 0))
        self.gears = Toggle(switches, "Gear shifts", lambda on: self.send(f"gearshifts {int(on)}"))
        self.gears.pack(anchor="w")
        self.cruise = Toggle(switches, "Quieter at a steady cruise", lambda on: self.send(f"set cruise_quiet {int(on)}"))
        self.cruise.pack(anchor="w")

    def _power(self, what):
        if not self.can_query:
            return messagebox.showinfo("Virtual Car Sound", "The Pi's software is older than this app: update it first.",
                                       parent=self.root)
        moving = self.car.speed_pedal and self.car.speed_pedal[0] > 0
        text = ("Restart the sound engine? The sound stops for several seconds." if what == "restart" else
                "Reboot the Pi? The sound is gone for a minute or so, and the speakers may hiss until it's back.")
        if messagebox.askokcancel("Virtual Car Sound", ("The car is moving. " if moving else "") + text, parent=self.root):
            self.send(what)
            self._notice("Restarting the engine..." if what == "restart" else "Rebooting the Pi. It reconnects by itself.")

    def _notice(self, text):
        self.notice, self.notice_until = text, time.monotonic() + bc.NOTICE_SEC
        self._say(text)

    def _say(self, msg):
        self.message.config(text=msg)
        if msg:
            self.message.pack(fill="x", before=self.tabs, pady=(0, 8))
        else:
            self.message.pack_forget()

    def _choose_link(self):
        w = tk.Toplevel(self.root, bg=CARD, padx=16, pady=14)
        w.title("Connection")
        w.transient(self.root)
        tk.Label(w, text="The Pi's SSH login, for Wi-Fi (leave empty for Bluetooth)", bg=CARD, fg=TEXT).pack(anchor="w")
        box = ttk.Entry(w, width=40)
        box.insert(0, self.where or "")
        box.pack(fill="x", pady=8)
        tk.Label(w, text="For example omar@192.168.1.20", bg=CARD, fg=MUTED).pack(anchor="w")

        def go(_=None):
            where = box.get().strip()
            if where.startswith("-"):
                return
            w.destroy()
            self.link.close()
            self._event("disconnected", None)
            self.events = queue.Queue()      # nothing late from the old link
            make = remembered(where)
            self.link, self.where = make(self.events), where

        box.bind("<Return>", go)
        ttk.Button(w, text="Connect", command=go).pack(anchor="e", pady=(10, 0))
        box.focus_set()

    def _rev_off(self):
        self.rev.cancel()
        self.rev.value = 0
        self.rev._draw()
        self.send("rev off")

    def _pick(self):
        chosen = self.list.curselection()
        if chosen:
            self.voice_touched = time.monotonic()
            self.send(f"voice {self.voices[chosen[0]]}")

    def _set_voices(self, names):
        if names != self.voices:
            self.voices = names
            self.list.delete(0, "end")
            self.list.insert("end", *names)

    def _add_log(self, line):
        at_end = self.log.yview()[1] > 0.99
        self.log.config(state="normal")
        self.log.insert("end", line + "\n")
        if int(self.log.index("end-1c").split(".")[0]) > 3000:
            self.log.delete("1.0", "500.0")
        self.log.config(state="disabled")
        if at_end:
            self.log.see("end")

    def _status(self, st):
        nat = st.get("nat")
        name = st.get("v", "")
        if name in self.voices and time.monotonic() - self.voice_touched > HOLD_SEC:
            i = self.voices.index(name)
            if self.list.curselection() != (i,):
                self.list.selection_clear(0, "end")
                self.list.selection_set(i)
                self.list.see(i)
        self.volume.show(st.get("vol", 1.0))
        self.cruise.show(st.get("cq", True))
        msg = st.get("msg", "")
        if nat:
            self.gears.show(nat.get("gears", True))
            self.realism.show(nat.get("real", True))
            for s, v in zip(self.mix, nat.get("mix", [])):
                s.show(v / 100)
            for s, v in zip(self.eq, nat.get("eq", [])):
                s.show(v)
            if "eq" not in nat:
                msg = msg or "The Pi's software is older than this app: the EQ and car queries need it updated."
            parts = [f"{nat.get('kmh', st.get('kmh', 0)):5.1f} km/h", f"gear {nat.get('g', '-')}", f"{nat.get('rpm', 0):5.0f} rpm",
                     "car live" if st.get("car") else "no car data" + (f" ({st['why']})" if st.get("why") else "")]
            if st.get("sel"):
                parts.insert(1, f"in {st['sel']}")
            if nat.get("td"):
                parts.append(f"test: {nat['td']}")
            if nat.get("ur"):
                parts.append(f"{nat['ur']} audio gaps")
            self.live.config(text="   ".join(parts))
        else:
            self.live.config(text="")
            if st.get("svc", "running") == "running":
                msg = msg or "The Pi isn't playing the sound itself (native sound is off), so these controls do little."
        self._say(st.get("msg") or (self.notice if time.monotonic() < self.notice_until else msg))

    def _pump(self):
        for _ in range(300):
            try:
                kind, data = self.events.get_nowait()
            except queue.Empty:
                break
            try:
                self._event(kind, data)
            except (ValueError, KeyError, struct.error) as e:       # one garbled message isn't the end
                self._add_log(f"(ignored a bad {kind} message: {e})")
        self.root.after(20, self._pump)

    def _event(self, kind, data):
        if kind == "status":
            self._status(json.loads(data))
        elif kind == "telemetry":
            _, flags, speed, pedal = struct.unpack_from("<BBHB", data)
            self.car.speed_pedal = (speed / 100, pedal / 2) if flags & 1 else None
        elif kind == "obd":
            self.car.piece(data)
        elif kind == "reply":
            self.car.reply(*data)
        elif kind == "log":
            self._add_log(data.decode("utf-8", "replace"))
        elif kind == "voice":
            if data == b"#end":
                self._set_voices(self._incoming)
                self._incoming = []
            else:
                self._incoming.append(data.decode("utf-8"))
        elif kind == "voices":
            self._set_voices(json.loads(data))
        elif kind == "matches":
            self.car.show_matches(data)
        elif kind == "notice":
            self._notice(data.decode("utf-8"))
        elif kind == "link":
            self.state.config(text=data)
        elif kind == "connected":
            self.connected, self.can_query = True, data
            self._incoming = []
            self.dot.config(fg=GOOD)
            for b in self.power:              # never this computer
                b.config(state="disabled" if isinstance(self.link, LocalLink) else "normal")
            self.state.config(text="Connected")
        elif kind == "disconnected":
            self.connected = False
            self.car.speed_pedal = None
            self.dot.config(fg=MUTED)
            for b in self.power:
                b.config(state="disabled")
            self.live.config(text="")
            self.state.config(text="Lost the Pi. Reconnecting...")
            if self.car.usb is None:
                self.car.stop()

    def close(self):
        self.car.close()
        self.link.close()
        self.root.destroy()


def remembered(where: str | None = None):
    """What makes the link: over SSH to `where` ("": Bluetooth), kept for next time; None: as last time."""
    try:
        if where is None:
            where = json.loads(REMEMBERED.read_text())["ssh"]
        else:
            REMEMBERED.parent.mkdir(parents=True, exist_ok=True)
            REMEMBERED.write_text(json.dumps({"ssh": where}))
    except (OSError, ValueError, KeyError, TypeError):
        where = where or ""

    def make(events):
        return SshLink(events, where) if where else BleLink(events)
    make.where = where
    return make


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--ssh", metavar="USER@PI", help="over Wi-Fi, through SSH")
    how.add_argument("--bluetooth", action="store_true", help="over Bluetooth")
    how.add_argument("--local", action="store_true", help="an engine on this computer instead of the Pi")
    args = ap.parse_args()
    root = tk.Tk()
    App(root, LocalLink if args.local else remembered("" if args.bluetooth else args.ssh))
    root.mainloop()


if __name__ == "__main__":
    main()
