#!/usr/bin/env python3
"""Keeps CommunityShadersCompat.json in step with the settings Bottled Shaders and Community Shaders have.

Presets made for Community Shaders get the parity values of each Bottled Shaders-only setting they leave out. This
check fails when a scene-controllable setting only this build has is in neither "parity" nor "exempt", when an entry
names a setting Community Shaders now has too, when a "csDefaults" entry is not a setting both builds have, or when "bottledShadersOnlyFeatures" disagrees with the feature lists.

Community Shaders' settings come from a committed snapshot; refresh it after an upstream merge with
    python tools/check-preset-compat.py --update-snapshot --cs-ref upstream/dev
"""

from __future__ import annotations

import argparse
import io
import json
import re
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
TABLE = REPO / "package/SKSE/Plugins/CommunityShaders/CommunityShadersCompat.json"
SNAPSHOT = REPO / "tools/cs-settings-snapshot.json"
GENERATOR = REPO / "cmake/generate_scene_settings_catalog.py"
ENTRY = re.compile(r'\s*\{ "([^"]*)", "[^"]*", "([^"]*)", "([^"]*)",')


def collect_settings(source_dir: Path) -> dict[str, list[str]]:
    """Feature short name -> sorted JSON paths of its scene-controllable settings, from the catalog generator."""
    with tempfile.TemporaryDirectory() as out_dir:
        subprocess.run(
            [sys.executable, str(GENERATOR), "--source-dir", str(source_dir), "--out-dir", out_dir],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        settings: dict[str, set[str]] = {}
        catalog = Path(out_dir) / "SceneSettingsCatalog.generated.cpp"
        for line in catalog.read_text(encoding="utf-8").splitlines():
            match = ENTRY.match(line)
            if match:
                feature, group, key = match.groups()
                settings.setdefault(feature, set()).add("/".join(part for part in (group, key) if part))
    return {feature: sorted(paths) for feature, paths in sorted(settings.items())}


def update_snapshot(ref: str) -> int:
    archive = subprocess.run(["git", "-C", str(REPO), "archive", "--format=tar", ref, "src", "cmake", "features"], check=True, capture_output=True).stdout
    with tempfile.TemporaryDirectory() as root:
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
            tar.extractall(root, filter="data")
        settings = collect_settings(Path(root))
    SNAPSHOT.write_text(json.dumps({"ref": ref, "settings": settings}, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {SNAPSHOT.relative_to(REPO)}: {len(settings)} features from {ref}")
    return 0


def covers(entry: str, path: str) -> bool:
    return path == entry or path.startswith(entry + "/")


def check() -> int:
    table = json.loads(TABLE.read_text(encoding="utf-8"))
    cs = json.loads(SNAPSHOT.read_text(encoding="utf-8"))["settings"]
    bs = collect_settings(REPO)
    only_features = set(table.get("bottledShadersOnlyFeatures", []))
    parity = table.get("parity", {})
    exempt = table.get("exempt", {})
    cs_defaults = table.get("csDefaults", {})
    errors: list[str] = []

    for feature, values in parity.items():
        if not isinstance(values, dict):
            errors.append(f"parity.{feature} must be an object of setting values")
    for feature, values in cs_defaults.items():
        if not isinstance(values, dict):
            errors.append(f"csDefaults.{feature} must be an object of setting values")
    for feature, paths in exempt.items():
        if not isinstance(paths, list) or not all(isinstance(path, str) for path in paths):
            errors.append(f"exempt.{feature} must be a list of setting paths")
    if errors:
        print("\n".join(errors))
        return 1

    for feature in sorted(set(bs) - set(cs) - only_features):
        errors.append(f"{feature} is only in Bottled Shaders: add it to bottledShadersOnlyFeatures")
    for feature in sorted(only_features & set(cs)):
        errors.append(f"{feature} is in Community Shaders now: remove it from bottledShadersOnlyFeatures")
    for feature in sorted(only_features - set(bs)):
        errors.append(f"{feature} in bottledShadersOnlyFeatures is not a feature with scene settings here")

    for feature in sorted(set(bs) & set(cs)):
        entries = list(parity.get(feature, {})) + list(exempt.get(feature, []))
        for path in sorted(set(bs[feature]) - set(cs[feature])):
            if not any(covers(entry, path) for entry in entries):
                errors.append(f"{feature}/{path} is only in Bottled Shaders: add it to parity (the value that looks like Community Shaders) or exempt")
        for entry in entries:
            if any(covers(entry, path) for path in cs[feature]):
                errors.append(f"{feature}/{entry} is in Community Shaders now: remove it from parity/exempt")

    for feature, values in cs_defaults.items():
        for key in values:
            if not any(covers(key, path) for path in cs.get(feature, [])) or not any(covers(key, path) for path in bs.get(feature, [])):
                errors.append(f"csDefaults {feature}/{key} is not a setting both builds have")

    for feature in sorted((set(parity) | set(exempt)) - set(bs)):
        errors.append(f"{feature} in parity/exempt has no scene settings here")

    if errors:
        print("\n".join(errors))
        print(f"\n{len(errors)} problem(s) in {TABLE.relative_to(REPO)}")
        return 1
    print("OK: CommunityShadersCompat.json covers every Bottled Shaders-only setting.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--update-snapshot", action="store_true", help="regenerate the Community Shaders snapshot from --cs-ref")
    parser.add_argument("--cs-ref", default="upstream/dev", help="git ref of Community Shaders (default: upstream/dev)")
    args = parser.parse_args()
    return update_snapshot(args.cs_ref) if args.update_snapshot else check()


if __name__ == "__main__":
    sys.exit(main())
