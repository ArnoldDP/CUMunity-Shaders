#!/usr/bin/env python3
"""Carry Scene Manager weather tuning from one tuned weather per type to every weather of that type.

You tune one archetype weather per type in game (clear, cloudy, rain, storm, snow, fog). Those values live in
your SceneManager.json, on top of the active preset pack. This script writes a copy of that pack in which every
other weather of the same type carries your changes:

- A setting the pack gives the target weather its own value for is moved by the change you made to the
  archetype: scaled by the same ratio for positive quantities (densities, colours, scales), shifted by the same
  amount for offsets (exposure EV, temperatures, heights, angles).
- A setting the pack does not vary between the two weathers takes your value as it is. Fog and aerosol densities
  are then scaled by how much nearer the target weather's vanilla fog distance is than the archetype's, since
  vanilla sets a region's haze through that distance.

The copy is a preset pack: apply it in the Presets page. Your SceneManager.json still wins over it, so the
archetypes themselves, and any weather you tune by hand later, keep your values.

Usage:
  python tools/scene_weather_archetypes.py --weathers weathers.jsonl --pack "<Presets>/Vanilla DRT"
      --scene SceneManager.json --settings SettingsUser.json --out "<mod>/.../Presets/Vanilla DRT Archetypes"
      [--write]

--weathers is a houseCARL records export of WTHR with EditorID, Flags and the fog distances (format=json,
to_file). Without --write the script only reports what it would do.
"""

from __future__ import annotations

import argparse
import copy
import json
import math
import re
import shutil
import sys
from pathlib import Path

PERIODS = ("Dawn", "Sunrise", "Day", "Sunset", "Dusk", "Night")

# The weather each type is tuned on, by its scene key
ARCHETYPES = {
    "clear": "0x81A~Skyrim.esm",  # SkyrimClear
    "cloudy": "0x12F89~Skyrim.esm",  # SkyrimCloudy
    "rain": "0xC821F~Skyrim.esm",  # SkyrimOvercastRain
    "storm": "0xC8220~Skyrim.esm",  # SkyrimStormRain
    "snow": "0x4D7FB~Skyrim.esm",  # SkyrimOvercastSnow
    "fog": "0xC821E~Skyrim.esm",  # SkyrimFog
}

# Features whose archetype values are carried; anything else tuned on an archetype is reported and left alone
FEATURES = {
    "PhysicalSky": "Physical Sky",
    "ExponentialHeightFog": "Exponential Height Fog",
    "CloudShadows": "Cloud Shadows",
    "ImageBasedLighting": "Image Based Lighting",
    "PostProcessing": "Post Processing",
}

# Realms, scripted moments, interior lighting effects and the world map: they keep the pack and global settings
EXCLUDED_PREFIXES = (
    "FXWthr", "Lux_FXWthr", "DefaultWeather", "WorldMapWeather", "EditorCloudPreview", "TESTCloudyRain",
    "HelgenAttack", "Blackreach", "Sovngarde", "SoulCairn", "aaaLuc", "DLC1Eclipse", "DLC1FalmerValley",
    "DLC2Apocrypha", "SolitudeBluePalace", "BloatedMansGrottoFog", "EC_SS_", "zzzCH", "zzzCO", "GnW",
    "_SS_Supernova", "_NV_Perpetual", "0JoleeHole", "zVaneRealm", "ksws03_", "DeadlandsMidwood", "GRVECemetery",
)

# Settings that are offsets rather than amounts: the change is added, not multiplied
ADDITIVE = re.compile(r"(EV$|Compensation|Temperature|Tint|Offset|Bias|Angle|Deg$|Height\d?$|Hue|Shift)")
# Densities that vanilla's fog distance stands for, scaled by the ratio of fog distances
FOG_DENSITY = {
    ("ExponentialHeightFog", (), "fogDensity"),
    ("ExponentialHeightFog", (), "fogDensity2"),
    ("PhysicalSky", ("aerosolScatter",), "x"),
    ("PhysicalSky", ("aerosolScatter",), "y"),
    ("PhysicalSky", ("aerosolScatter",), "z"),
    ("PhysicalSky", ("aerosolAbsorption",), "x"),
    ("PhysicalSky", ("aerosolAbsorption",), "y"),
    ("PhysicalSky", ("aerosolAbsorption",), "z"),
}
FOG_RATIO_LIMITS = (0.5, 2.0)
MARKER = ".scene_weather_archetypes"


def scene_key(formid: str) -> str:
    """'00081A:Skyrim.esm' -> '0x81A~Skyrim.esm', the key Scene Manager files weathers under."""
    local, plugin = formid.split(":", 1)
    return f"0x{int(local, 16):X}~{plugin}"


def classify(editor_id: str, flags: str) -> str | None:
    """The weather's type, or None for weathers left alone."""
    if not flags or flags == "0" or "SkyStaticsAlwaysVisible" in flags:
        return None
    if editor_id.startswith(EXCLUDED_PREFIXES):
        return None
    if "Snow" in flags:
        return "storm" if "VolcanicAshStorm" in editor_id else "snow"
    if "Rainy" in flags:
        return "storm" if "Storm" in editor_id else "rain"
    if "Cloudy" in flags:  # vanilla's "Cloudy" class holds its fog, overcast and ash weathers
        return "fog"
    if "Pleasant" in flags:
        return "cloudy" if "Cloudy" in editor_id else "clear"
    return None


def read_weathers(path: Path) -> dict[str, dict]:
    weathers = {}
    with path.open(encoding="utf-8") as stream:
        rows = [json.loads(line) for line in stream if line.strip()]
    for row in rows[1:]:  # line 1 is the export's manifest
        fields = {field["path"]: field.get("value") for field in row.get("fields", [])}
        editor_id = row.get("editorid") or ""
        weathers[scene_key(row["formid"])] = {
            "editorId": editor_id,
            "type": classify(editor_id, str(fields.get("Flags") or "")),
            "fogDay": float(fields.get("FogDistanceDayFar") or 0.0),
            "fogNight": float(fields.get("FogDistanceNightFar") or 0.0),
        }
    return weathers


def leaves(node, path=()):
    """(path, key, value) for every setting in an overwrite file or settings block."""
    for key, value in node.items():
        if key.startswith("_"):
            continue
        if isinstance(value, dict):
            yield from leaves(value, path + (key,))
        else:
            yield path, key, value


def read_set(directory: Path) -> tuple[dict, dict]:
    """Settings in one overwrite directory, by (feature, path, key), and the file each feature came from."""
    values, files = {}, {}
    if not directory.is_dir():
        return values, files
    for file in sorted(directory.glob("*.json")):
        data = json.loads(file.read_text(encoding="utf-8"))
        feature = data.get("_feature") or file.stem.rsplit("_", 1)[-1]
        files.setdefault(feature, file.name)
        for path, key, value in leaves(data):
            values.setdefault((feature, path, key), value)  # the first file read wins, as in the game
    return values, files


class Pack:
    """The active preset pack's scene layers: per-weather sets, time of day, and its baseline."""

    def __init__(self, root: Path, settings_user: dict):
        self.root = root
        self.weather: dict[str, dict] = {}
        weather_root = root / "Weather"
        if weather_root.is_dir():
            for directory in weather_root.iterdir():
                if directory.is_dir():
                    sets = {period: read_set(directory / period)[0] for period in PERIODS}
                    sets[None] = read_set(directory)[0]
                    self.weather[directory.name] = sets
        self.time_of_day = {period: read_set(root / "TimeOfDay" / period)[0] for period in PERIODS}
        self.time_of_day[None] = read_set(root / "TimeOfDay")[0]
        self.baseline = {}
        for short, display in FEATURES.items():
            block = copy.deepcopy(settings_user.get(display) or {})
            pack_file = root / "Baseline" / f"{short}.json"
            if pack_file.is_file():
                for path, key, value in leaves(json.loads(pack_file.read_text(encoding="utf-8"))):
                    node = block
                    for step in path:
                        node = node.setdefault(step, {})
                    node[key] = value
            for path, key, value in leaves(block):
                self.baseline[(short, path, key)] = value

    def per_period(self, weather: str) -> bool:
        """Whether the pack's set for this weather is per period. Period folders are read first, so they decide."""
        sets = self.weather.get(weather)
        return bool(sets) and any(sets[period] for period in PERIODS)

    def active_set(self, weather: str, period: str | None, flat: bool = False) -> dict:
        """The pack's values for a weather at a period: its per-period set, or its flat set when the weather resolves
        flat (the pack's own mode, or the user's)."""
        sets = self.weather.get(weather)
        if not sets:
            return {}
        return sets[None] if flat or not period or not self.per_period(weather) else sets[period]

    def underlying(self, weather: str, period: str | None, address, flat: bool = False) -> object:
        """What the weather shows for a setting at a period before the user's own entries: its own set, else the
        time-of-day layer, else the baseline."""
        active = self.active_set(weather, period, flat)
        if address in active:
            return active[address]
        for layer in (self.time_of_day.get(period), self.time_of_day[None]):
            if layer and address in layer:
                return layer[address]
        return self.baseline.get(address)


def is_number(value) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def carry(user, archetype_base, target_base, address) -> object:
    """The archetype's change, from archetype_base to user, applied to target_base."""
    if not (is_number(user) and is_number(archetype_base) and is_number(target_base)):
        return user
    if math.isclose(archetype_base, target_base, rel_tol=1e-6, abs_tol=1e-9):
        return user
    _, path, key = address
    name = "/".join(path + (key,))
    if not ADDITIVE.search(name) and archetype_base > 0 and target_base > 0 and user >= 0:
        result = target_base * (user / archetype_base)
    else:
        result = target_base + (user - archetype_base)
    return round(result) if isinstance(user, int) else result


def fog_ratio(archetype: dict, target: dict, period: str | None) -> float:
    def distance(weather):
        if period in ("Night",):
            return weather["fogNight"]
        if period in ("Dawn", "Dusk"):
            return math.sqrt(max(weather["fogDay"], 1.0) * max(weather["fogNight"], 1.0))
        return weather["fogDay"]

    near, far = distance(target), distance(archetype)
    if near <= 0 or far <= 0:
        return 1.0
    return min(max(far / near, FOG_RATIO_LIMITS[0]), FOG_RATIO_LIMITS[1])


def archetype_entries(scene: dict, key: str, report: list) -> tuple[list, bool]:
    """The archetype's active user entries, and whether they are per period."""
    config = scene.get("weather", {}).get(key) or {}
    per_period = bool(config.get("timeOfDayEnabled"))
    active = []
    for entry in config.get("entries", []):
        if entry.get("paused") or entry.get("deleted"):
            continue
        if bool(entry.get("period")) != per_period:
            continue  # the inactive saved set
        if entry["feature"] not in FEATURES:
            report.append(f"  skipped {entry['feature']} {'/'.join(entry.get('path', []) + [entry['setting']])} (feature not carried)")
            continue
        active.append(entry)
    return active, per_period


def set_value(data: dict, path, key, value):
    node = data
    for step in path:
        node = node.setdefault(step, {})
    node[key] = value


def build(args) -> int:
    weathers = read_weathers(args.weathers)
    scene = json.loads(args.scene.read_text(encoding="utf-8"))
    settings_user = json.loads(args.settings.read_text(encoding="utf-8"))
    pack = Pack(args.pack, settings_user)
    report: list[str] = []
    # Per output directory and feature: the values to write there
    writes: dict[tuple[str, str | None, str], dict] = {}

    for kind, archetype in ARCHETYPES.items():
        if archetype not in weathers:
            report.append(f"{kind}: archetype {archetype} is not in the load order; skipped")
            continue
        entries, archetype_per_period = archetype_entries(scene, archetype, report)
        targets = [key for key, w in weathers.items() if w["type"] == kind and key != archetype]
        report.append(f"{kind}: {weathers[archetype]['editorId']} -> {len(targets)} weathers, {len(entries)} tuned settings"
                      f"{' per time of day' if archetype_per_period else ''}")
        for target in targets:
            per_period = pack.per_period(target) or (target not in pack.weather and archetype_per_period)
            for entry in entries:
                address = (entry["feature"], tuple(entry.get("path", [])), entry["setting"])
                source_period = entry.get("period")
                periods = (PERIODS if not source_period else (source_period,)) if per_period else (None,)
                if not per_period and source_period:
                    continue  # a flat target cannot hold one period's value
                for period in periods:
                    value = entry["value"]
                    if address in pack.active_set(target, period):
                        # The pack tunes this weather itself: move its value by the archetype's change
                        archetype_base = pack.underlying(archetype, period, address, flat=not archetype_per_period)
                        value = carry(value, archetype_base, pack.underlying(target, period, address), address)
                    elif address in FOG_DENSITY and is_number(value):
                        value *= fog_ratio(weathers[archetype], weathers[target], period)
                    writes.setdefault((target, period, entry["feature"]), {})[(address[1], address[2])] = value

    excluded = sorted(w["editorId"] for w in weathers.values() if w["type"] is None)
    report.append(f"left alone ({len(excluded)}): {', '.join(excluded)}")
    print("\n".join(report))
    print(f"{len(writes)} files to write, {sum(len(v) for v in writes.values())} values")

    if not args.write:
        return 0

    out = args.out
    if out.exists():
        if not (out / MARKER).exists():
            print(f"refusing to replace {out}: it was not made by this script", file=sys.stderr)
            return 1
        shutil.rmtree(out)
    shutil.copytree(args.pack, out)
    (out / MARKER).write_text("Generated by tools/scene_weather_archetypes.py; rebuilt on every run.\n", encoding="utf-8")
    old_manifest = out / f"{args.pack.name}.json"
    manifest = json.loads(old_manifest.read_text(encoding="utf-8"))
    old_manifest.unlink()
    manifest["name"] = out.name
    manifest["description"] = (f"{args.pack.name} with the weather tuning of one archetype weather per type carried to "
                               f"every weather of that type. " + manifest.get("description", ""))
    (out / f"{out.name}.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    for (target, period, feature), values in writes.items():
        directory = out / "Weather" / target / (period or "")
        directory.mkdir(parents=True, exist_ok=True)
        _, files = read_set(directory)
        file = directory / files.get(feature, f"Archetypes_{feature}.json")
        data = json.loads(file.read_text(encoding="utf-8")) if file.exists() else {
            "_feature": feature,
            "_metadata": {"description": f"Archetype tuning for {weathers[target]['editorId']}",
                          "timeOfDayEnabled": period is not None},
        }
        for (path, key), value in values.items():
            set_value(data, path, key, value)
        file.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--weathers", type=Path, required=True)
    parser.add_argument("--pack", type=Path, required=True)
    parser.add_argument("--scene", type=Path, required=True)
    parser.add_argument("--settings", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--write", action="store_true")
    return build(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
