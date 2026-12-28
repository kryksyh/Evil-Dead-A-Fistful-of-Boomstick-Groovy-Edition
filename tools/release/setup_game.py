"""Prepare a local disc and build the native host for this platform."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
GAME = ROOT / "game"
MANIFEST = json.loads((ROOT / "recomp/disc.json").read_bytes())
EXE = "evil_dead_recomp.exe"


def pick():
    try:
        import tkinter as tk
        from tkinter.filedialog import askdirectory
        window = tk.Tk()
        window.withdraw()
        try:
            result = askdirectory(parent=window, title="Select your extracted Xbox disc folder containing Default.xbe",
                                  mustexist=True)
        finally:
            window.destroy()
    except ImportError:
        result = input("Path to the folder containing Default.xbe: ").strip().strip('"')
    if not result:
        raise SystemExit("No game folder selected.")
    return Path(result)


def verify_disc(source, manifest=MANIFEST):
    def check(name):
        path = source / name
        if not path.is_file():
            raise ValueError(f"Missing {name}. Select the extracted disc folder that contains Default.xbe.")
        with path.open("rb") as f:
            if hashlib.file_digest(f, "sha256").hexdigest() != manifest[name]:
                raise ValueError(f"Unsupported or modified disc file: {name}. Check README.md for the supported version.")
    check("Default.xbe")
    for name in manifest:
        if name != "Default.xbe":
            check(name)


def install_disc(source):
    # Never put custom data into the player's source, or edit a developer junction.
    if GAME.is_symlink() or GAME.is_junction():
        raise ValueError("Setup needs a separate release folder. The game directory is a link.")
    if GAME.exists():
        if source and source.resolve() != GAME.resolve():
            raise ValueError("This folder already contains game data. Run without a path to verify it, or use a fresh extraction.")
        verify_disc(GAME)
        return
    source = (source or pick()).resolve(strict=True)
    if source.is_file() and source.name.lower() == "default.xbe":
        source = source.parent
    print(f"Verifying {len(MANIFEST)} disc files ...", flush=True)
    verify_disc(source)
    with tempfile.TemporaryDirectory(dir=ROOT) as tmp:
        stage = Path(tmp) / "game"
        for name in MANIFEST:
            dest = stage / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source / name, dest)
        stage.rename(GAME)


def run(tool, *args):
    if tool in ("build_jason_arcade.py", "build_crystal_lake.py"):
        print("Preparing bonus content", flush=True)
    else:
        print(f"Running {tool} ...", flush=True)
    subprocess.run([sys.executable, "-B", "-u", ROOT / "tools" / tool, *args], cwd=ROOT, check=True)


def prepare(run=run):
    for folder in ("lighting", "museum", "crystal-lake", "costumes/equip"):
        (ROOT / "media" / folder).mkdir(parents=True, exist_ok=True)
    ash = "game/ANM/ASH.XBD"
    outfit = "game/ANM/AKT.XBD"
    run("build_ash_model.py", ash, "game/ANM/AHD.XBD")
    run("build_jason_arcade.py")
    run("build_crystal_lake.py")
    run("build_stage_lights.py")
    run("build_ash_costume.py", ash, "media/costumes/medieval-ash.dds", outfit)
    run("build_costume_preview.py", outfit, "game/gfx/Guns.xmf", "media/costumes/ash-preview.bin")
    run("bake_wardrobe_detail.py")
    run("build_museum_gallery.py")
    run("release/media.py")


def extracted_folder(source):
    if not (source / "Default.xbe").is_file() and (source / "game/Default.xbe").is_file():
        return source / "game"
    return source


def xbe_digest(source):
    """Read just the executable, without extracting or modifying the image."""
    if source.is_dir():
        source = extracted_folder(source) / "Default.xbe"
    if source.name.lower() == "default.xbe":
        with source.open("rb") as stream:
            actual = hashlib.file_digest(stream, "sha256").hexdigest()
    else:
        sys.path.insert(0, str(ROOT / "launcher"))
        from disc import DiscError, Image
        with source.open("rb") as stream:
            try:
                image = Image(stream, ["Default.xbe"])
            except DiscError as error:
                raise ValueError(str(error)) from error
            location = image.entries.get("default.xbe")
            if not location or not 0 < location[1] <= 32 * 1024 * 1024:
                raise ValueError("Missing or invalid Default.xbe in the Xbox image.")
            offset, size = location
            stream.seek(offset)
            actual = hashlib.sha256(stream.read(size)).hexdigest()
    return actual


def disc_revision(actual):
    # The portable Windows launcher packages only the U.S. manifest.
    if actual == MANIFEST["Default.xbe"]:
        return "U.S.", MANIFEST
    if os.name != "posix":
        raise ValueError("Unsupported Xbox executable for this host. See BUILDING.md for supported releases.")
    if __package__:
        from . import revisions
    else:
        import revisions
    edition = revisions.identify(actual)
    return edition, revisions.disc(edition, MANIFEST)


def identify_xbe(source):
    actual = xbe_digest(source)
    print(f"Default.xbe SHA-256: {actual}")
    edition, manifest = disc_revision(actual)
    print(f"Matched {edition} Xbox release. Full setup checks {len(manifest)} files.")


def install_native(source):
    # Reuse the launcher reader, which imports into an empty tree and checks
    # Default.xbe before streaming any of the other manifest entries.
    if GAME.is_symlink():
        raise ValueError("Refusing to install into a game directory link.")
    if GAME.exists():
        if source and source.resolve() != GAME.resolve():
            raise ValueError("game/ already exists. Omit the path to reuse it, or use a clean checkout.")
        _, manifest = disc_revision(xbe_digest(GAME))
        verify_disc(GAME, manifest)
        return
    if not source:
        raise ValueError("Supply a supported Xbox ISO, XISO or extracted disc folder.")
    sys.path.insert(0, str(ROOT / "launcher"))
    from disc import DiscError, import_game
    _, manifest = disc_revision(xbe_digest(source))
    print(f"Importing and verifying {len(manifest)} disc files ...", flush=True)
    with tempfile.TemporaryDirectory(dir=ROOT) as tmp:
        stage = Path(tmp) / "game"
        try:
            import_game(source, stage, manifest, lambda *_: None, lambda: None)
        except DiscError as error:
            raise ValueError(str(error)) from error
        stage.rename(GAME)


def build_native(source):
    if not shutil.which("cmake"):
        raise ValueError("Install CMake and the dependencies in BUILDING.md first.")
    try:
        import capstone
    except ImportError as error:
        raise ValueError("Install capstone==5.0.7 in the build environment first.") from error
    install_native(source)
    marker = ROOT / ".setup-incomplete"
    marker.touch()
    run("release/guest.py")
    build = ROOT / "build-native"
    subprocess.run(["cmake", "-S", ROOT, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                    "-DBOOMSTICK_HOST_ONLY=OFF", f"-DPython3_EXECUTABLE={sys.executable}"], check=True)
    subprocess.run(["cmake", "--build", build, "--config", "Release",
                    "--parallel", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL", "4")], check=True)
    name = "Boomstick.app" if sys.platform == "darwin" else "evil_dead_recomp"
    target = build / name
    if not target.exists():
        target = build / "Release" / name
    if not target.exists():
        raise ValueError(f"Missing native build output: {name}")
    marker.unlink()
    print(f"Ready. Launch {target}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disc", type=Path, nargs="?", help="Extracted Xbox game directory, or ISO/XISO on macOS and Linux")
    parser.add_argument("--source", action="store_true", help="Build from source even with a supplied executable")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--identify-xbe", action="store_true", help="Identify the executable in a folder, ISO or XISO without installing")
    mode.add_argument("--verify-disc", action="store_true", help="Check the supplied folder without installing")
    args = parser.parse_args()
    if args.identify_xbe:
        identify_xbe(args.disc or GAME)
        return
    if args.verify_disc:
        folder = extracted_folder(args.disc or GAME)
        _, manifest = disc_revision(xbe_digest(folder))
        verify_disc(folder, manifest)
        print("Disc verification passed.")
        return
    if os.name == "posix":
        build_native(args.disc)
        return
    build = args.source or not (ROOT / EXE).is_file()
    compile_cmd = ROOT / "tools/release/compile.cmd"
    if build:
        import imageio_ffmpeg
        subprocess.run([compile_cmd, "--check"], cwd=ROOT, check=True)
    install_disc(args.disc)
    marker = ROOT / ".setup-incomplete"
    marker.touch()
    if build:
        run("release/guest.py")
    prepare()
    if build:
        subprocess.run([compile_cmd, sys.executable, imageio_ffmpeg.get_ffmpeg_exe()], cwd=ROOT, check=True)
    target = ROOT / "build" / EXE if build else ROOT / EXE
    if not target.is_file():
        raise ValueError(f"Missing game executable: {target}")
    marker.unlink()
    print(f"\nReady. Launch {target}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Setup could not finish: {error}")
