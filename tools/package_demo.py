#!/usr/bin/env python3
"""Package the current working source (including uncommitted changes), no binaries."""
import hashlib
from pathlib import Path
import zipfile

REPO = Path(__file__).resolve().parents[1]


def main():
    paths = {REPO / "Makefile", REPO / "README.md"}
    allowed = {".c", ".h", ".py", ".json", ".cfg", ".md", ".sh"}
    for folder in ("peer", "tracker", "tools"):
        for path in (REPO / folder).rglob("*"):
            relative = path.relative_to(REPO)
            if (path.is_file() and not path.is_symlink() and
                    not any(part in {"build", "__pycache__", ".downloads", "shared", "cache", "torrents"}
                            or part.endswith(".dSYM") for part in relative.parts) and
                    (path.suffix in allowed or path.name in {"Makefile", "sconfig"})):
                paths.add(path)
    for name in ("FINAL_DEMO.md", "PARTNER_MAC.md", "RECOVERY_VALIDATION.md", "PROTOCOL_DECISIONS.md", "SOURCES.md", "TWO_MACHINE_DEMO.md"):
        paths.add(REPO / "docs" / name)
    output = REPO / "demo/dist/CS4390_Demo_Source.zip"
    output.parent.mkdir(parents=True, exist_ok=True)
    checksums = []
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(paths):
            relative = path.relative_to(REPO).as_posix()
            data = path.read_bytes()
            archive.writestr("CS4390_Demo/" + relative, data)
            checksums.append(f"{hashlib.sha256(data).hexdigest()}  {relative}")
        archive.writestr("CS4390_Demo/CONTENTS.sha256", "\n".join(checksums) + "\n")
    with zipfile.ZipFile(output) as archive:
        assert archive.testzip() is None
        assert all(not name.endswith((".o", ".a", ".so", ".pyc")) for name in archive.namelist())
    print(f"Created {output} ({output.stat().st_size:,} bytes; {len(paths)} source/documentation files)")


if __name__ == "__main__":
    main()
