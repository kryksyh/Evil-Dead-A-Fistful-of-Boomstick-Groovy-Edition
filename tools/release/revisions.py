"""Supported disc and translation manifests. Localizations share the U.S. edits."""
import json
import os
from pathlib import Path

if __package__:
    from . import germany
else:
    import germany

META = Path(__file__).resolve().parents[2] / "recomp"
US = "U.S."
DE = "Germany"
RU = "USA/Europe (Russian localization)"
RUSSIAN = json.loads((META / "russian.json").read_bytes())
EXECUTABLES = {
    US: (META / "xbe.sha256").read_text().strip(),
    DE: germany.REVISION["xbe"],
    RU: RUSSIAN["disc"]["Default.xbe"],
}


def identify(digest):
    for edition, expected in EXECUTABLES.items():
        if digest == expected and (edition == US or os.name == "posix"):
            return edition
    raise ValueError("Unsupported Xbox executable for this host. See BUILDING.md for supported releases.")


def disc(edition, us):
    if edition == DE:
        return germany.disc_manifest(us)
    if edition == RU:
        return us | RUSSIAN["disc"]
    return us


def translations(edition):
    if edition == DE:
        return germany.REVISION["translated"]
    us = json.loads((META / "translated.json").read_bytes())
    if edition == RU:
        return us | RUSSIAN["translated"]
    return us
