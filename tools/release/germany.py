"""Address and patch coordinates for the German Xbox release.

All inputs use the upstream U.S. coordinates. Only the metadata and the
handwritten additions are relocated. The translator reads the original XBE.
"""
import json
from pathlib import Path
import re

META = Path(__file__).resolve().parents[2] / "recomp"
REVISION = json.loads((META / "germany.json").read_bytes())


def disc_manifest(us):
    files = us.copy()
    files["Default.xbe"] = REVISION["xbe"]
    for path in REVISION["absent"]:
        del files[path]
    return files


def address(va):
    # The menu routine ends 16 bytes earlier. Alignment moves D3D and
    # subsequent sections another 16 bytes. Some frontend constants have
    # an additional 8-byte displacement within .rdata.
    if va in {0x157F5C, 0x157F68, 0x157F80, 0x157F94, 0x157FD8, 0x158060}:
        return va - 0x28
    if 0x4E6D8 <= va <= 0xDB2D0:
        return va - 0x10
    if 0xDB2E0 <= va < 0x1666000:
        return va - 0x20
    return va


def metadata(target):
    target.mkdir()
    for name in ("functions", "identified_functions", "labels", "abi_functions"):
        filename = name + ".json"
        rows = json.loads((META / filename).read_bytes())
        for row in rows:
            for field in ("start", "end", "address"):
                if field in row:
                    row[field] = f"0x{address(int(row[field], 16)):08X}"
            for field in ("calls_to", "called_by"):
                if field in row:
                    row[field] = [f"0x{address(int(v, 16)):08X}" for v in row[field]]
            if row.get("name", "").startswith("sub_"):
                row["name"] = f"sub_{address(int(row['name'][4:], 16)):08X}"
            if "size" in row:
                row["size"] = int(row["end"], 16) - int(row["start"], 16)
            if row.get("start") in ("0x0004B290", "0x0004B2B4") and "num_instructions" in row:
                row["num_instructions"] -= 4
        (target / filename).write_text(json.dumps(rows), encoding="ascii")


# First affected edit (1-based), cumulative change in generated line count.
# Chunk 2 contains two translations of the menu with different entry points.
# These coordinates are valid only for the base hashes in germany.json.
LINE_DELTAS = {
    "recomp_0002.c": ((19576, -10), (27087, -20)),
    "recomp_0003.c": ((59487, -4),),
    "recomp_0005.c": ((11009, -2), (18956, -9)),
}


def edit_line(filename, line):
    for start, delta in reversed(LINE_DELTAS.get(filename, ())):
        if line >= start:
            return line + delta
    return line


# In the title edits, text addresses are zero-padded. Data references are
# in DSOUND, .rdata, .data and the high end of BSS. Leave masks, arena
# sizes, floating-point bits and other immediates alone.
TOKEN = re.compile(rb"(sub_|loc_|0x)([0-9A-Fa-f]{5,8})(?![0-9A-Fa-f])")


def replacement(line):
    def relocate(match):
        prefix, digits = match.groups()
        va = int(digits, 16)
        if prefix == b"0x":
            code = len(digits) == 8 and 0x11000 <= va < 0x1549C0
            data = 0x14E3F0 <= va <= 0x16DDA0 or 0x136E840 <= va <= 0x165B5D0
            if not (code or data):
                return match[0]
        return prefix + f"{address(va):0{len(digits)}X}".encode("ascii")
    return TOKEN.sub(relocate, line)
