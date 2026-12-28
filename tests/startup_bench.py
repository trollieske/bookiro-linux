#!/usr/bin/env python3
"""How fast Bookiro starts, measured from outside. Not part of the suite.

    tests/startup_bench.py [--runs 12] [--items 0,30,3000] [--steps beb] NAME=BINARY ...

Each run is a new process with an isolated home, offscreen and rendered in
software. Several builds are run in turn, so that a busy machine is shared
fairly. "Cold" has an empty QML disk cache, "warm" one from an earlier run.
The system's own file cache is warm in both. On a processor with fast and slow
cores, pin it to the fast ones with taskset, or the runs fall in two groups. Times are milliseconds from just
before the process is started:

  first        the first frame is swapped
  interactive  the event loop turns after it, so a key would be answered
  settled      the last frame of the start, with every cover in view decoded

STEPS run after that: b open a book, e leave it, p play (muted), 0-4 visit a
page; each reports how long until it is on screen.
"""
import argparse, json, os, shutil, statistics, struct, subprocess, sys, tempfile, time, wave, zipfile, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def probe():
    out = ROOT / "build/startup-probe.so"
    source = ROOT / "tests/startup_probe.cpp"
    if not out.exists() or out.stat().st_mtime < source.stat().st_mtime:
        root = subprocess.check_output(["qmake6", "-query", "QT_INSTALL_HEADERS"], text=True).strip()
        names = ["Core", "Gui", "Network", "Qml", "QmlModels", "Quick"]
        subprocess.check_call(["c++", "-std=c++17", "-O1", "-fPIC", "-shared", "-mno-direct-extern-access", f"-I{root}",
                               *[f"-I{root}/Qt{n}" for n in names], str(source), "-o", str(out),
                               *[f"-lQt6{n}" for n in names]])
    return out


def cover(path, seed, width=400, height=600):
    raw = b"".join(b"\0" + bytes((x * (seed % 7 + 1) + y * 3 + c * 60) & 255 for x in range(width) for c in range(3))
                   for y in range(height))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 1)) + chunk(b"IEND", b""))


def home(root, count):
    """A made-up library: half books, a sixth audiobooks, the rest podcasts."""
    for name in ("config/Bookiro", ".config/omarchy", "library", "covers", "cache", "run"):
        (root / name).mkdir(parents=True, exist_ok=True)
    os.chmod(root / "run", 0o700)
    (root / ".config/omarchy/language").write_text("no\n")
    for i in range(12):
        cover(root / f"covers/{i}.png", i)
    rows, state = [], {"welcomeSeen": 1}
    for i in range(count):
        kind = 0 if i % 6 < 3 else 1 if i % 6 == 3 else 2
        row = dict(title=f"Tittel nummer {i} fra nord", author=f"Forfatter {i % 40}", kind=kind,
                   key=str(root / f"library/{i}") + (".epub" if kind == 0 else ".wav") if kind < 2 else f"{i:064x}",
                   ext=("EPUB", "M4B", "RSS")[kind], cover=(root / f"covers/{i % 12}.png").as_uri() if i % 5 else "")
        if kind == 2:
            row.update(source="https://example.org/a.mp3", feed=f"https://example.org/{i % 20}")
        rows.append(row)
        if i % 3 == 0:
            state["progress" + row["key"]] = f"{i % 90 + 5}%"
            state["pos" + row["key"]] = json.dumps(dict(updated=1000 + i, locator=dict(href="a.xhtml", locations=dict(progression=.4))))
            state["marks" + row["key"]] = json.dumps([dict(page=1, start=5, end=9, label="Et sted", offset=.1)])
    if rows:
        state["recent"] = json.dumps([r["key"] for r in rows[:24]])
        text = "".join(f"<p>{'Isen sang under støvlene da hun gikk ut på fjorden. ' * 6}</p>" for _ in range(60))
        with zipfile.ZipFile(rows[0]["key"], "w") as book:
            book.writestr("META-INF/container.xml", '<container><rootfile full-path="b.opf"/></container>')
            book.writestr("b.opf", "<package>" + "".join(f'<item id="c{n}" href="{n}.xhtml"/>' for n in range(12))
                          + "".join(f'<itemref idref="c{n}"/>' for n in range(12)) + "</package>")
            for n in range(12):
                book.writestr(f"{n}.xhtml", text)
        with wave.open(rows[3]["key"], "w") as tape:
            tape.setparams((1, 2, 22050, 0, "NONE", ""))
            tape.writeframes(b"\0\0" * 22050 * 120)
    quoted = lambda value: json.dumps(str(value), ensure_ascii=True).replace("\\u", "\\x")
    (root / "config/Bookiro/Bookiro.conf").write_text(
        "[General]\nlibrary=\"@ByteArray(" + json.dumps(rows).replace("\\", "\\\\").replace('"', '\\"') + ")\"\n\n[state]\n"
        + "".join(f"{k.encode().hex()}={quoted(v)}\n" for k, v in state.items()))


def awake(seconds=0.25):
    """A laptop core that has idled starts slow, by up to three times. Wake them all first."""
    children = []
    for cpu in os.sched_getaffinity(0):
        if not (child := os.fork()):
            os.sched_setaffinity(0, {cpu})
            end = time.monotonic() + seconds
            while time.monotonic() < end:
                pass
            os._exit(0)
        children.append(child)
    for child in children:
        os.waitpid(child, 0)


def launch(binary, root, steps, extra):
    env = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "LC_ALL", "XDG_RUNTIME_DIR")}
    if "p" not in steps:
        env["XDG_RUNTIME_DIR"] = str(root / "run")
    env.update(HOME=str(root), XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"),
               DBUS_SESSION_BUS_ADDRESS="unix:path=/dev/null", QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               LD_PRELOAD=str(probe()), PROBE_STEPS=steps, **extra)
    awake()
    begun = time.monotonic_ns()
    # The steps come after a pause, in which the cores would doze off again.
    busy = [subprocess.Popen(["chrt", "-i", "0", "taskset", "-c", str(cpu), sys.executable, "-c", "while True: pass"])
            for cpu in os.sched_getaffinity(0)] if steps else []
    try:
        done = subprocess.run([binary], env=env, capture_output=True, text=True, timeout=60)
    finally:
        for child in busy:
            child.kill()
            child.wait()
    if done.returncode or "settled" not in done.stdout:
        sys.exit(f"{binary} failed:\n{done.stdout}\n{done.stderr}")
    if done.stderr.strip():
        print(done.stderr.strip(), file=sys.stderr)
    out, last = {}, 0
    for line in done.stdout.splitlines():
        name, value = line.split()[:2]
        if name.startswith(("VmHWM", "RssAnon")):
            if name[:-1] not in out:
                out[name[:-1]] = int(value) / 1024
            continue
        at = (int(value) - begun) / 1e6
        if name == "settled":
            out["settled"], out["frames"] = last, out.pop("count")
        elif "." in name:
            step, what = name.split(".")
            if what == "asked":
                asked = at
            else:
                out[f"{step} {what}"] = at - asked
        else:
            if name in ("first", "frame"):
                last = at
                out["count"] = out.get("count", 0) + 1
            if name != "frame":
                out[name] = at
    out.pop("count", None)
    return out


def main():
    options = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    options.add_argument("--runs", type=int, default=12)
    options.add_argument("--items", default="0,30,3000")
    options.add_argument("--steps", default="")
    options.add_argument("--caches", default="cold,warm")
    options.add_argument("--env", action="append", default=[])
    options.add_argument("binaries", nargs="+")
    args = options.parse_args()
    builds = dict(b.split("=", 1) if "=" in b else (Path(b).name, b) for b in args.binaries)
    extra = dict(e.split("=", 1) for e in args.env)
    probe()
    print(f"load {os.getloadavg()[0]:.1f}, {args.runs} runs each: median (min-max)")
    for count in map(int, args.items.split(",")):
        with tempfile.TemporaryDirectory(prefix="bk-startup-") as folder:
            homes = {}
            for name in builds:
                homes[name] = Path(folder) / name
                home(homes[name], count)
            for cache in args.caches.split(","):
                results = {name: [] for name in builds}
                for turn in range(-1, args.runs):
                    for name, binary in builds.items():
                        if cache == "cold":
                            shutil.rmtree(homes[name] / "cache")
                            (homes[name] / "cache").mkdir()
                        got = launch(binary, homes[name], args.steps, extra)
                        if turn >= 0:
                            results[name].append(got)
                for name, rows in results.items():
                    print(f"{count:>5} {cache} {name}")
                    for key in rows[0]:
                        values = [r[key] for r in rows if key in r]
                        print(f"      {key:<14}{statistics.median(values):8.1f}  ({min(values):.1f}-{max(values):.1f})")
                    sys.stdout.flush()


main()
