"""Sound packs: patches and their recordings, brought to the Pi as one zip.

A pack is a zip named *.vcspack.zip (tools/make_pack.py builds one on the computer):

    pack.json                 {"format": 1, "name": "...", "patches": [{"name": "...", "file": "patches/x.json"}, ...]}
    patches/*.json            the patches; they name their recordings relative to themselves (../sounds/...)
    sounds/...                the recordings

Put it in the inbox -- the folder inbox/ beside this file (scp it there, or copy it there from
a USB stick) -- or leave it at the top of a USB stick that is mounted under /media, /run/media
or /mnt. The engine looks every few seconds while it runs (main.py --native-sound): the zip is
unpacked into packs/<name>/, each patch is checked (it parses, its recordings are there), and
the good ones join the sounds the phone can pick. A pack of the same name replaces the one
installed. A zip in the inbox is removed once it's in (it is large); one that fails is renamed
*.failed with a *.failed.txt beside it saying why. A stick's zip is left alone and remembered,
so it isn't unpacked again.

    python packs.py            install whatever is waiting, list what's installed
"""
from __future__ import annotations

import json
import os
import re
import shutil
import time
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
INBOX = HERE / "inbox"
PACKS = HERE / "packs"
SUFFIX = ".vcspack.zip"
SEEN = PACKS / "seen.json"                 # sticks' zips already unpacked: path -> [size, mtime]
MOUNTS = ("/media", "/run/media", "/mnt")
MAX_UNPACKED = 4 << 30                     # bytes: refuse a zip that claims more


def _strip_comments(text: str) -> str:
    """A patch is JSON with // comments on lines of their own or after a value."""
    out = []
    for line in text.split("\n"):
        i, quoted, esc = 0, False, False
        while i < len(line):
            c = line[i]
            if quoted:
                esc = (c == "\\") and not esc
                if c == '"' and not esc:
                    quoted = False
            elif c == '"':
                quoted = True
            elif c == "/" and line[i:i + 2] == "//":
                line = line[:i]
                break
            i += 1
        out.append(line)
    return "\n".join(out)


def load_patch(path: Path) -> dict:
    return json.loads(_strip_comments(path.read_text(encoding="utf-8")))


def recordings(patch: dict) -> list[str]:
    """Every file a patch names (a node's file / cycles, a loops node's recordings)."""
    found = []

    def walk(v):
        if isinstance(v, dict):
            for k, x in v.items():
                if k in ("file", "cycles") and isinstance(x, str):
                    found.append(x)
                else:
                    walk(x)
        elif isinstance(v, list):
            for x in v:
                walk(x)
    walk(patch.get("nodes", []))
    return found


def _safe_name(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9._-]+", "_", name).strip("._") or "pack"


def _unpack(zip_path: Path, log) -> str:
    """Unpacks one zip into packs/<name>/; returns the pack's name. Raises ValueError with why not."""
    try:
        z = zipfile.ZipFile(zip_path)
    except (zipfile.BadZipFile, OSError) as e:
        raise ValueError(f"not a complete zip ({e}): the copy was cut short, copy it again")
    with z:
        names = z.namelist()
        if "pack.json" not in names:
            raise ValueError("no pack.json in it: not a sound pack (make one with tools/make_pack.py)")
        total = 0
        for info in z.infolist():
            p = Path(info.filename)
            if p.is_absolute() or ".." in p.parts:
                raise ValueError(f"a file that would land outside the pack: {info.filename}")
            total += info.file_size
        if total > MAX_UNPACKED:
            raise ValueError(f"unpacks to {total >> 20} MB: more than a pack may be")
        PACKS.mkdir(exist_ok=True)
        free = shutil.disk_usage(PACKS).free
        if total + (200 << 20) > free:
            raise ValueError(f"needs {total >> 20} MB, only {free >> 20} MB free on the card")
        try:
            meta = json.loads(z.read("pack.json").decode("utf-8"))
            name = _safe_name(str(meta["name"]))
            if meta.get("format") != 1 or not isinstance(meta.get("patches"), list):
                raise KeyError("format")
        except (KeyError, ValueError, UnicodeDecodeError):
            raise ValueError("pack.json isn't one this version understands")
        tmp = PACKS / f".{name}.unpacking"
        log(f"packs: unpacking {zip_path.name} ({total >> 20} MB): a big one takes minutes; keep the Pi on")
        shutil.rmtree(tmp, ignore_errors=True)
        try:
            z.extractall(tmp)
        except Exception as e:                      # a truncated zip, a full card
            shutil.rmtree(tmp, ignore_errors=True)
            raise ValueError(f"couldn't unpack it ({e})")
    bad = [why for _, _, why in _check(tmp, meta) if why]
    good = len(meta["patches"]) - len(bad)
    if good == 0:
        shutil.rmtree(tmp, ignore_errors=True)
        raise ValueError("none of its patches can play: " + "; ".join(bad[:3]))
    os.sync()                       # onto the card before the zip goes: a power cut now must not leave empty files
    dest = PACKS / name
    old = PACKS / f".{name}.old"
    shutil.rmtree(old, ignore_errors=True)
    if dest.exists():
        dest.rename(old)
    tmp.rename(dest)
    shutil.rmtree(old, ignore_errors=True)
    log(f"packs: installed '{name}' from {zip_path.name}: {good} sound(s)"
        + (f"; left out: {'; '.join(bad[:3])}" if bad else ""))
    return name


def _check(root: Path, meta: dict):
    """Each patch of a pack: (name, path, why it can't play or '')."""
    for entry in meta.get("patches", []):
        try:
            name, rel = str(entry["name"]), str(entry["file"])
        except (KeyError, TypeError):
            yield "?", root, "an entry without a name and file"
            continue
        path = root / rel
        if Path(rel).is_absolute() or ".." in Path(rel).parts or not path.is_file():
            yield name, path, f"{name}: {rel} isn't in the pack"
            continue
        try:
            patch = load_patch(path)
        except (ValueError, OSError) as e:
            yield name, path, f"{name}: the patch doesn't parse ({e})"
            continue
        missing = [f for f in recordings(patch) if not (path.parent / f).is_file()]
        yield name, path, (f"{name}: {len(missing)} recording(s) missing, e.g. {missing[0]}" if missing else "")


def _waiting() -> list[Path]:
    """Pack zips in the inbox and at the top of mounted sticks, not yet dealt with."""
    found = []
    try:
        INBOX.mkdir(exist_ok=True)
        found += sorted(p for p in INBOX.iterdir() if p.name.endswith(SUFFIX))
    except OSError:
        pass
    try:
        seen = json.loads(SEEN.read_text()) if SEEN.exists() else {}
    except (ValueError, OSError):
        seen = {}
    for base in MOUNTS:
        try:
            tops = [Path(base)] + [d for d in Path(base).iterdir() if d.is_dir()]
            tops += [e for d in tops[1:] for e in d.iterdir() if e.is_dir()]     # /media/<user>/<stick>
        except OSError:
            continue
        for d in tops:
            try:
                for p in sorted(d.iterdir()):
                    if p.name.endswith(SUFFIX) and p.is_file():
                        st = p.stat()
                        if seen.get(str(p)) != [st.st_size, int(st.st_mtime)]:
                            found.append(p)
            except OSError:
                continue
    return found


# a zip still being copied: wait until it stops growing. A zip's end is written last, so one without
# it is only part of a copy: a slow link can pause for a while, so it gets COPY_STALL_SEC to go on
COPY_STALL_SEC = 600.0
_sizes: dict[str, tuple[tuple[int, float], float]] = {}     # (size, mtime), and since when it's been that
_partial: set[str] = set()                                  # said once: still being copied


def install_waiting(log=print) -> bool:
    """Unpacks every pack zip that's waiting. True if what's installed changed."""
    changed = False
    for zp in _waiting():
        try:
            st = zp.stat()
        except OSError:
            continue
        now = (st.st_size, st.st_mtime)
        was, since = _sizes.get(str(zp), (None, 0.0))
        if was != now:                           # first seen, or still growing: look again next time
            _sizes[str(zp)] = (now, time.monotonic())
            continue
        if not zipfile.is_zipfile(zp) and time.monotonic() - since < COPY_STALL_SEC:
            if str(zp) not in _partial:
                _partial.add(str(zp))
                log(f"packs: {zp.name} isn't complete yet ({st.st_size >> 20} MB so far): waiting for the rest")
            continue
        _sizes.pop(str(zp), None)
        _partial.discard(str(zp))
        in_inbox = zp.parent == INBOX
        try:
            _unpack(zp, log)
            changed = True
            why = ""
        except ValueError as e:
            why = str(e)
            log(f"packs: {zp.name} not installed: {why}")
        if in_inbox:
            try:
                if why:
                    zp.rename(zp.with_name(zp.name + ".failed"))
                    zp.with_name(zp.name + ".failed.txt").write_text(why + "\n")
                else:
                    zp.unlink()
            except OSError:
                pass
        else:                                    # a stick: leave it there, remember it either way
            try:
                seen = json.loads(SEEN.read_text()) if SEEN.exists() else {}
            except (ValueError, OSError):
                seen = {}
            seen[str(zp)] = [st.st_size, int(st.st_mtime)]
            try:
                PACKS.mkdir(exist_ok=True)
                SEEN.write_text(json.dumps(seen))
            except OSError:
                pass
    return changed


def stamp() -> tuple:
    """Changes when a pack is added, replaced or deleted (also by hand). Cheap: no patch is read."""
    found = []
    try:
        for d in PACKS.iterdir():
            if d.is_dir() and not d.name.startswith("."):
                for p in (d / "pack.json", d / "patches"):
                    found.append((str(p), p.stat().st_mtime_ns if p.exists() else 0))
    except OSError:
        pass
    return tuple(sorted(found))


def installed() -> dict[str, str]:
    """The sounds of every installed pack that can play: the name the phone shows -> the patch file."""
    out: dict[str, str] = {}
    try:
        dirs = sorted(d for d in PACKS.iterdir() if d.is_dir() and not d.name.startswith("."))
    except OSError:
        return out
    for d in dirs:
        try:
            meta = json.loads((d / "pack.json").read_text(encoding="utf-8"))
        except (ValueError, OSError):
            continue
        for name, path, why in _check(d, meta):
            if why:
                continue
            shown = name
            n = 2
            while shown in out:
                shown = f"{name} ({n})"
                n += 1
            out[shown] = str(path)
    return out


if __name__ == "__main__":
    for _ in range(2):                           # twice: the first look only notes each zip's size
        install_waiting()
    for name, path in installed().items():
        print(f"{name}  ->  {path}")
