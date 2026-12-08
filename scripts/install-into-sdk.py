#!/usr/bin/env python3
"""Put the OmniBoot source into a HiChip HCRTOS SDK tree, and check the result.

    scripts/install-into-sdk.py --check SDK    compare only: what is in SDK now
    scripts/install-into-sdk.py SDK            copy source/ and overlay/ into SDK, then verify

SDK is the top of the HCRTOS tree: the directory that holds components/, board/ and configs/
(hclinux/SOURCE/avp inside release hclinux-2024.02.y.2).

It is no more than two copies:

    source/   ->  SDK/components/applications/apps-bootloader/source/
    overlay/  ->  SDK/

done with a look first. FILES.tsv records, for every file here, the SHA-256 of the vendor's
version at tag-hclinux-2024.02.y.2 and of the version the released loader was built from. A
file in SDK that is neither means a different SDK release or local changes, and nothing is
copied unless you pass --force. Files of the SDK that are not listed are never touched.
"""
import hashlib
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    arguments = [a for a in sys.argv[1:] if not a.startswith("--")]
    options = {a for a in sys.argv[1:] if a.startswith("--")}
    if len(arguments) != 1 or options - {"--check", "--force"}:
        sys.exit(__doc__.strip())
    sdk = Path(arguments[0])
    for need in ("components/applications/apps-bootloader/source", "components/kernel/source/drivers/lcd",
                 "build/Makefile.rules", "configs"):
        if not (sdk / need).exists():
            sys.exit(f"install-into-sdk: {sdk} does not look like the HCRTOS SDK tree (no {need})")

    rows = [line.split("\t") for line in (HERE / "FILES.tsv").read_text().splitlines()]
    rows = [dict(zip(rows[0], row)) for row in rows[1:]]
    rows = [row for row in rows if row["path"].startswith(("source/", "overlay/"))]
    state = {"identical already": [], "vendor's version (to replace)": [], "absent (to add)": [], "different": []}
    for row in rows:
        target = sdk / row["sdk_path"]
        if not (HERE / row["path"]).is_file() or digest(HERE / row["path"]) != row["sha256"]:
            sys.exit(f"install-into-sdk: {row['path']} here does not match FILES.tsv; this copy is damaged")
        if not target.exists():
            # only files that are new, or that replace nothing of the vendor's, may be absent
            kind = "absent (to add)" if row["changed"] == "new" or row["sdk_path"].startswith("configs/vf320_") \
                else "different"
        elif digest(target) == row["sha256"]:
            kind = "identical already"
        elif row["base_sha256"] and digest(target) == row["base_sha256"]:
            kind = "vendor's version (to replace)"
        else:
            # our device tree replaces the reference board's file of the same name
            kind = "vendor's version (to replace)" if row["origin"] == "device" else "different"
        state[kind].append(row)

    print(f"{len(rows)} files: " + ", ".join(f"{len(found)} {kind}" for kind, found in state.items()))
    for row in state["different"]:
        print(f"  different or missing: {row['sdk_path']}")
    if state["different"] and "--force" not in options:
        sys.exit("install-into-sdk: SDK is not release hclinux-2024.02.y.2 as HiChip tagged it (or has local "
                 "changes in these files). Nothing was copied; --force copies anyway.")
    if "--check" in options:
        return

    for row in rows:
        target = sdk / row["sdk_path"]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(HERE / row["path"], target)
        target.chmod((HERE / row["path"]).stat().st_mode & 0o777)
    wrong = [row["sdk_path"] for row in rows if digest(sdk / row["sdk_path"]) != row["sha256"]]
    if wrong:
        sys.exit(f"install-into-sdk: after copying, these differ from the release: {wrong}")
    print(f"install-into-sdk: {len(rows)} files in {sdk} are now the ones the released loader was built from")
    print("install-into-sdk: configure with `make O=output-bl vf320_omniboot_bl_defconfig` (docs/BUILD.md)")


if __name__ == "__main__":
    main()
