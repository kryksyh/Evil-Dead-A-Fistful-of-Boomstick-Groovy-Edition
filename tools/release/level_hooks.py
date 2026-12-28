"""Apply gameplay clock and camera hooks in build copies.

The release manifests still verify the full upstream translation and its edits.
Use guest labels rather than line numbers so menu edits cannot move a hook.
"""
import argparse
from pathlib import Path
import re


# Only periodic branches guarding emissions, quake updates and dog health.
# Keep the frame counter for actor scheduling, menu input and work staggering.
DIVISIONS = {
    1: (0x2FBFB, 0x303B2),
    2: (0x5672C,),
    3: (0x641ED, 0x6669F),  # FriendlyDog, actor particles
    4: (0x84E66, 0x84EC7, 0x84F6E, 0x855F9, 0x8565B, 0x85702, 0x90FB5, 0x9762F, 0x98380,
        0x9869B, 0x98A7A, 0x9A191, 0x9A2CE, 0x9A594, 0x9A6F4,
        0x9AAA6, 0x9AAE7, 0x9AB6E, 0x9ABF4, 0x9AC33, 0x9AC7F,
        0xA2009),  # quake debris
}
MASKS = {
    0: (0x1F028,),
    2: (0x56673, 0x57050),
    3: (0x66D8B, 0x66E18),
    4: (0x84417, 0x844FD, 0x84E01, 0x882C9, 0x95611, 0x9777B, 0x97906, 0x986E9, 0x987A8,
        0x988AD, 0x9899C, 0x9D438, 0xA1E94, 0xA667D),  # quake, chainsaw exhaust
}
# At full detail the actor and chainsaw can bypass their reduced-rate masks.
FULL_RATE = {3: (0x66D82,), 4: (0xA664D,)}


def patch(source, chunk, address):
    blocks = source.split("\n\n")
    counter = f"0x{address(0x1628154):X}"
    divisions = {address(va) for va in DIVISIONS.get(chunk, ())}
    masks = {address(va) for va in MASKS.get(chunk, ())}
    full_rate = {address(va) for va in FULL_RATE.get(chunk, ())}
    targets = divisions | masks | full_rate
    if chunk == 0:
        targets.add(address(0x2348A))
    if chunk == 1:
        targets.add(address(0x42DFA))

    # Overlapping guest entry points can emit a label in two C functions.
    seen = set()
    for i, block in enumerate(blocks):
        label = re.match(r"loc_([0-9A-F]{8}): ;", block)
        if not label or (va := int(label[1], 16)) not in targets:
            continue
        if va == address(0x2348A):
            # This block is reached only after the lock-on and recenter
            # checks. Zero horizontal input normally leaves strafe follow
            # and recent-target steering enabled. Bypass both while tilting
            # and supply the one yaw value expected by the orbit solver.
            old = "fp_push(look_x);"
            new = f"""if (manual_camera && look_y != 0.0f && look_x == 0.0f &&
        !MEM32(0x{address(0x1609E20):X})) {{
        MEMF(0x{address(0x1651E84):X}) = 0.0f;
        fp_push(0.0);
        goto loc_{address(0x2357A):08X};
    }}
    {old}"""
        elif va == address(0x42DFA):
            # Talk, Read and Use share this sine. Keep the original speed,
            # amplitude, x87 stack and the non-pulsing prompt variants.
            old = f"RECOMP_FP_PC(fp_top() * MEMF(0x{address(0x1628150):X}))"
            new = "recomp_level_ticks()"
        elif va in full_rate:
            if f"eax = MEM32(0x{address(0x1650A40):X});" not in block:
                raise ValueError(f"Unexpected detail check at {va:#x}")
            old = "CMP_EQ(_fa, _fb)"
            new = "CMP_EQ(_fa, _fb) && recomp_level_due(1, 0)"
        elif va in divisions:
            # Some emitters pass the zero remainder as an argument. Leave
            # the quotient and nonzero remainders intact when skipping.
            remainder = re.search(r"edx = \(uint32_t\)\(_dividend % \(uint32_t\)(.+)\); }", block)
            if not remainder or f"eax = MEM32({counter});" not in block or "cmp edx, 0 " not in block:
                raise ValueError(f"Unexpected field division at {va:#x}")
            old = remainder[0]
            new = old + f"\n    edx = recomp_level_due({remainder[1]}, 0) ? 0u : (edx ? edx : 1u);"
        else:
            # The two actor particle paths use opposite halves of a pair.
            odd = va == address(0x66D8B)
            old = "TEST_Z(_fa, _fb)" if odd else "TEST_NZ(_fa, _fb)"
            if f"MEM8({counter})" not in block or "/* test " not in block:
                raise ValueError(f"Unexpected field mask at {va:#x}")
            new = f"!recomp_level_due(_fb + 1u, {int(odd)})"
        if block.count(old) != 1:
            raise ValueError(f"Unexpected gameplay instruction at {va:#x}")
        blocks[i] = block.replace(old, new)
        seen.add(va)
    if targets - seen:
        raise ValueError(f"Missing gameplay hooks: {sorted(map(hex, targets - seen))}")
    return '#include "level_clock.h"\n' + "\n\n".join(blocks)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--german", action="store_true")
    args = parser.parse_args()
    address = int
    if args.german:
        import germany
        address = germany.address
    text = patch(args.source.read_text(encoding="utf-8"), int(args.source.stem[-4:]), address)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(text, encoding="utf-8")
