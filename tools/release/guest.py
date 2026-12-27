"""Preserve title-specific edits without bundling translated game code."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__:
    from . import germany
else:
    import germany

ROOT = Path(__file__).resolve().parents[2]
META = ROOT / "recomp"
GEN = ROOT / "src/recomp/gen"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def sources(folder):
    return {p.name: p.read_bytes().replace(b"\r\n", b"\n")
            for p in sorted(folder.iterdir()) if p.suffix in {".c", ".h"}}


def translate(runtime, target, xbe, german):
    metadata = META
    if german:
        metadata = target / "metadata"
        germany.metadata(metadata)
    cmd = [sys.executable, "-B", "-m", "tools.recomp", str(xbe), "--all",
           "--game-name", "Evil Dead: A Fistful Of Boomstick", "--split", "250",
           "--disasm-dir", str(metadata), "--abi-dir", str(metadata), "--func-id-dir", str(metadata),
           "--gen-dir", str(target), "-o", str(target / "report")]
    subprocess.run(cmd, cwd=runtime, check=True, env={**os.environ, "PYTHONHASHSEED": "0"})


def record(raw, current):
    """Store deleted line counts and just the replacement text. Coordinates are 1-based."""
    if raw.keys() != current.keys():
        raise ValueError("Expected the same generated files in both directories")
    manifest = {}
    for name, data in raw.items():
        path = META / (name + ".edits")
        manifest[name] = {"base": digest(data), "result": digest(current[name])}
        if data == current[name]:
            if path.exists():
                path.unlink()
            continue
        a, b = data.splitlines(keepends=True), current[name].splitlines(keepends=True)
        with path.open("wb") as out:
            for tag, i, j, k, l in difflib.SequenceMatcher(None, a, b).get_opcodes():
                if tag != "equal":
                    out.write(f"@@ {i+1} -{j-i} +{l-k} @@\n".encode())
                    out.writelines(b[k:l])
    (META / "translated.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")


def apply_edits(data, path, german=False):
    lines = data.splitlines(keepends=True)
    result = []
    cursor = 0
    edits = iter(path.read_bytes().replace(b"\r\n", b"\n").splitlines(keepends=True))
    for header in edits:
        begin, start, remove, add, end = header.split()
        index = (germany.edit_line(path.stem, int(start)) if german else int(start)) - 1
        if begin != b"@@" or end != b"@@" or not cursor <= index <= len(lines):
            raise ValueError(f"Invalid edit in {path.name} at {header!r}")
        result.extend(lines[cursor:index])
        cursor = index - int(remove)
        for _ in range(int(add)):
            line = next(edits)
            result.append(germany.replacement(line) if german else line)
    return b"".join(result + lines[cursor:])


def translation_manifest(german):
    if german:
        return germany.REVISION["translated"]
    return json.loads((META / "translated.json").read_bytes())


def verify(files, manifest, field):
    if files.keys() != manifest.keys():
        raise ValueError(f"Unexpected generated file set: {files.keys() ^ manifest.keys()}")
    for name, data in files.items():
        if digest(data) != manifest[name][field]:
            raise ValueError(f"{name} differs from the expected {field}. Check disc, tools and local edits.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, default=ROOT / "third_party/xboxrecomp")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--record", action="store_true", help="Maintainers only. Update edits from current gen/.")
    mode.add_argument("--check", action="store_true", help="Compare the local sources to the recorded result.")
    args = parser.parse_args()
    xbe = ROOT / "game/Default.xbe"
    if args.check:
        files = sources(GEN)
        header = digest(files.get("recomp_funcs.h", b""))
        german = header == germany.REVISION["translated"]["recomp_funcs.h"]["result"]
        manifest = translation_manifest(german)
        verify(files, manifest, "result")
        return
    actual = digest(xbe.read_bytes())
    german = actual == germany.REVISION["xbe"]
    if german and (os.name != "posix" or args.record):
        raise ValueError("German translation requires the SDL host and uses the shared U.S. title edits.")
    if not german and actual != (META / "xbe.sha256").read_text().strip():
        raise ValueError("Unsupported Default.xbe. See BUILDING.md for the supported discs.")
    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp)
        translate(args.runtime.resolve(), target, xbe, german)
        raw = sources(target)
    if args.record:
        record(raw, sources(GEN))
    manifest = translation_manifest(german)
    verify(raw, manifest, "base")
    for name, entry in manifest.items():
        if entry["base"] != entry["result"]:
            raw[name] = apply_edits(raw[name], META / (name + ".edits"), german)
    verify(raw, manifest, "result")
    # Never replace developer edits. A partial, matching tree is safe to finish.
    GEN.mkdir(parents=True, exist_ok=True)
    existing = sources(GEN)
    for name, data in existing.items():
        if raw.get(name) != data:
            raise ValueError(f"Back up local edits in {GEN} before generating ({name})")
    for name, data in raw.items():
        if name not in existing:
            (GEN / name).write_bytes(data)
    print(f"Verified {len(raw)} translated files including all title patches.")


if __name__ == "__main__":
    main()
