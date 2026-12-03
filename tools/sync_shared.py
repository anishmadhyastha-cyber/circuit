"""Copy shared/j1939_defs.h into each Arduino sketch directory.

Arduino IDE cannot include headers located outside a sketch folder, so this
script copies shared/j1939_defs.h into firmware/vehicle_ecu/ and
firmware/attacker/ (or checks that copies match with --check).
"""

import argparse
import shutil
import sys
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parent.parent
SOURCE_HEADER = ROOT_DIR / "shared" / "j1939_defs.h"
TARGET_SKETCH_DIRS = [
    ROOT_DIR / "firmware" / "vehicle_ecu",
    ROOT_DIR / "firmware" / "attacker",
]


def main() -> int:
    parser = argparse.ArgumentParser(description="Sync shared/j1939_defs.h into sketch folders.")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify sketch copies match shared/j1939_defs.h without modifying files.",
    )
    args = parser.parse_args()

    if not SOURCE_HEADER.is_file():
        print(f"ERROR: missing source header: {SOURCE_HEADER}", file=sys.stderr)
        return 1

    src_bytes = SOURCE_HEADER.read_bytes()
    out_of_sync = False

    for sketch_dir in TARGET_SKETCH_DIRS:
        if not sketch_dir.is_dir():
            print(f"ERROR: missing sketch folder: {sketch_dir}", file=sys.stderr)
            return 1
        dest = sketch_dir / SOURCE_HEADER.name
        if args.check:
            if not dest.is_file() or dest.read_bytes() != src_bytes:
                print(f"OUT OF SYNC: {dest.relative_to(ROOT_DIR)}")
                out_of_sync = True
            else:
                print(f"OK: {dest.relative_to(ROOT_DIR)}")
        else:
            shutil.copy2(SOURCE_HEADER, dest)
            print(f"Synced: {SOURCE_HEADER.relative_to(ROOT_DIR)} -> {dest.relative_to(ROOT_DIR)}")

    return 1 if out_of_sync else 0


if __name__ == "__main__":
    raise SystemExit(main())
