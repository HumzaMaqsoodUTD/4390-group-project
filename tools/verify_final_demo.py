#!/usr/bin/env python3
"""Recheck saved demo bytes and evidence without starting a server."""
import argparse
import json
from pathlib import Path
from final_demo import expected_files, file_md5, verify_receiver_files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, required=True)
    args = parser.parse_args()
    root = args.directory.expanduser().resolve()
    evidence = json.loads((root / "machine-b-evidence.json").read_text())
    if evidence.get("status") != "passed":
        raise SystemExit("This run did not pass; inspect machine-b-evidence.json and logs.")
    files = expected_files(evidence["config"])
    for number in range(3, 14):
        verify_receiver_files(root / f"peer{number}", files)
        print(f"Peer{number}: both files verified")
    for number in (2, 13):
        path = root / f"peer{number}/shared" / files["large"].name
        actual = file_md5(path)
        if actual != files["large"].md5:
            raise SystemExit(f"Peer{number} checksum mismatch")
        print(f"Peer{number} large MD5: {actual}")
    if min(evidence["large_download_seconds"].values()) < evidence["config"]["minimum_large_seconds"]:
        raise SystemExit("Large-file timing evidence is below the required minimum")
    print("PASS: saved files, sizes, MD5 values, cache cleanup, and recorded timing")


if __name__ == "__main__":
    main()
