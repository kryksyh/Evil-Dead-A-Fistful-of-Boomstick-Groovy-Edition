"""Export only release inputs. Never traverse game/, the working build or a profile."""
from argparse import ArgumentParser
from pathlib import Path, PurePosixPath
import hashlib
import stat
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
BASE = "EvilDead-Boomstick"
FIXED = """
.gitignore .gitattributes CMakeLists.txt README.md BUILDING.md PERFORMANCE.md THIRD_PARTY.md Setup.cmd recomplauncher.json
media/s-mart.png media/groovy-menu.png media/dearborn-map-paper.png media/achievement-groovy.wav media/page-flip-03.wav
media/costumes/ashley-voice.akv media/costumes/jason-mask-shell.obj media/costumes/sword-slash.wav
media/costumes/equip/ashley.wav media/costumes/equip/vortex-ashley.wav
media/costumes/equip/vortex-caught-ashley.wav media/costumes/equip/vortex-open.wav
media/crystal-lake/jason-face.png media/crystal-lake/jason-materials.png
third_party/rcheevos/LICENSE third_party/xboxrecomp/LICENSE third_party/xboxrecomp/NOTICE
third_party/xboxrecomp/CONTRIBUTORS.md third_party/xboxrecomp/LICENSES/README.md
third_party/xboxrecomp/LICENSES/LGPL-2.1.txt third_party/xboxrecomp/tools/recomp/data/win32_api_names.txt
tools/release/requirements.txt
""".split()
PATTERNS = """
launcher/*.py launcher/*.cs launcher/*.txt launcher/*.manifest launcher/*.sha256 launcher/art/*.png
src/*.c src/*.cpp src/*.inc src/*.h src/*.py
src/host/*.h src/host/windows/*.h src/host/windows/*.c src/host/windows/*.cpp src/host/sdl/*.c src/host/sdl/*.cpp src/host/sdl/*.h
src/host/macos/*.mm src/host/macos/*.inc
tests/*.cpp tests/launcher_options.cs tests/launcher_disc.py tests/launcher_recomp.py tests/launcher_updates.py tests/CMakeLists.txt tools/*.py tools/release/*.py tools/release/*.cmd tools/wardrobe_art/*.webp
media/costumes/*.dds assets/lake/opening-*.asf assets/lake/revival.asf
recomp/*.edits recomp/germany.json recomp/russian.json recomp/translated.json recomp/labels.json recomp/functions.json
recomp/identified_functions.json recomp/abi_functions.json recomp/disc.json recomp/xbe.sha256
third_party/rcheevos/**/*.c third_party/rcheevos/**/*.h
third_party/xboxrecomp/**/CMakeLists.txt third_party/xboxrecomp/**/*.c
third_party/xboxrecomp/**/*.h third_party/xboxrecomp/tools/**/*.py
""".split()


def files():
    inputs = set(FIXED)
    for pattern in PATTERNS:
        names = [p.relative_to(ROOT).as_posix() for p in ROOT.glob(pattern)]
        if not names:
            raise FileNotFoundError(pattern)
        inputs.update(names)
    for name in sorted(inputs):
        path = ROOT / name
        if not path.is_file() or path.resolve() != path or path.stat().st_size >= 100*1024*1024:
            raise ValueError(f"Invalid release input: {name}")
        if any(part.startswith((".", "build-")) for part in PurePosixPath(name).parts[:-1]):
            raise ValueError(name)
        if any(part in {"CMakeFiles", "build", "game", "gen", "out"} for part in path.relative_to(ROOT).parts):
            raise ValueError(name)
        yield name, path


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def export(destination, exe=None, wheels=None):
    if exe:
        sys.path.insert(0,str(ROOT/"launcher"))
        import portable
        return portable.export(destination, destination/f"{BASE}-Source.zip", exe, wheels)
    kind = "Source"
    name = f"{BASE}-{kind}"
    archive = destination / f"{name}.zip"
    checksum = archive.with_suffix(".zip.sha256")
    if archive.exists() or checksum.exists():
        raise FileExistsError(f"Choose a new output directory for {archive.name}")
    items = dict(files())
    with tempfile.TemporaryDirectory(dir=destination) as tmp:
        staging = Path(tmp) / archive.name
        with zipfile.ZipFile(staging, "w", zipfile.ZIP_DEFLATED, compresslevel=5) as bundle:
            for relative, path in items.items():
                data = path.read_bytes()
                if relative.endswith(".cmd"):
                    data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
                if relative.endswith(".exe") and "UnlockAllCostumes".encode("utf-16le") in data:
                    raise ValueError("Executable still contains the wardrobe test override")
                if relative.endswith((".py",".cpp",".h",".c",".cs",".edits",".md",".json",".txt",".cmd")):
                    text = data.lower().replace(b"\\", b"/")
                    if any(b"c:/" + folder in text for folder in (b"users/", b"evildeadrecomp/")):
                        raise ValueError(f"Developer path: {relative}")
                info = zipfile.ZipInfo(f"{name}/{relative}")
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (stat.S_IFREG | 0o644) << 16
                bundle.writestr(info, data)
        with zipfile.ZipFile(staging) as z:
            broken = z.testzip()
            if broken:
                raise ValueError(broken)
        staging.rename(archive)
    checksum.write_text(f"{sha(archive)}  {archive.name}\n", encoding="ascii")
    print(f"{archive.name}: {len(items)} files, {archive.stat().st_size:,} bytes")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--exe", type=Path, help="Also prepare a Windows review kit")
    parser.add_argument("--wheels", type=Path, help="Optional offline build cache for the Windows kit")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    export(args.output, None)
    if args.exe:
        export(args.output, args.exe.resolve(), args.wheels)
