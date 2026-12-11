#!/usr/bin/env python3
"""Packs patches and the recordings they use into one zip for the Pi (see packs.py).

    tools/make_pack.py out/forza.vcspack.zip soundcore/patches/*_game.json soundcore/patches/jetsons.json
    tools/make_pack.py --name "Game cars" pack.vcspack.zip soundcore/patches/agera_game.json

Then get it to the Pi: scp it into ~/virtual-car-sound/inbox/, or copy it to the top of a USB
stick and plug that in. The engine unpacks it within a few seconds and the sounds appear in the
phone's list.

In the zip the recordings sit under sounds/ and the patches under patches/, the patches
rewritten to name them from there (their // comments don't survive). A patch whose recordings
are missing here is left out, with a note.
"""
import argparse
import json
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import packs  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("zip", help=f"the pack to write: its name must end in {packs.SUFFIX}")
    ap.add_argument("patches", nargs="+", help="patch files")
    ap.add_argument("--name", default="", help="the pack's name (default: the zip's)")
    a = ap.parse_args()
    out = Path(a.zip)
    if not out.name.endswith(packs.SUFFIX):
        ap.error(f"the zip's name must end in {packs.SUFFIX}")
    name = a.name or out.name[:-len(packs.SUFFIX)]
    project = Path(__file__).resolve().parent.parent
    entries, stored, total = [], {}, 0
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        used = set()
        for p in map(Path, a.patches):
            try:
                patch = packs.load_patch(p)
            except (ValueError, OSError) as e:
                print(f"left out {p.name}: {e}")
                continue
            files = packs.recordings(patch)
            missing = [f for f in files if not (p.parent / f).is_file()]
            if missing:
                print(f"left out {p.name}: {len(missing)} recording(s) missing, e.g. {missing[0]}")
                continue
            where = {}
            for f in files:
                src = (p.parent / f).resolve()
                if src not in stored:
                    try:                                    # as it sits in the project, if it's in it
                        arc = "sounds/" + src.relative_to(project).as_posix().removeprefix("sounds/")
                    except ValueError:
                        arc = f"sounds/other/{len(stored)}_{src.name}"
                    stored[src] = arc
                    z.write(src, arc)
                    total += src.stat().st_size
                where[f] = "../" + stored[src]

            def rewrite(v):
                if isinstance(v, dict):
                    return {k: (where.get(x, x) if k in ("file", "cycles") and isinstance(x, str) else rewrite(x)) for k, x in v.items()}
                if isinstance(v, list):
                    return [rewrite(x) for x in v]
                return v
            patch["nodes"] = rewrite(patch.get("nodes", []))
            arc = f"patches/{p.name}"
            if arc in used:
                print(f"left out {p}: another {p.name} is already in the pack")
                continue
            used.add(arc)
            z.writestr(arc, json.dumps(patch, indent=1))
            entries.append({"name": str(patch.get("name") or p.stem), "file": arc})
        z.writestr("pack.json", json.dumps({"format": 1, "name": name, "patches": entries}, indent=1))
    if not entries:
        out.unlink()
        sys.exit("nothing to pack")
    print(f"{out}: {len(entries)} sound(s), {len(stored)} recordings ({total >> 20} MB unpacked, {out.stat().st_size >> 20} MB zipped)")


if __name__ == "__main__":
    main()
