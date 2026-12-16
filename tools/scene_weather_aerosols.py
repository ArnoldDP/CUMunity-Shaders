"""Give every weather a real-world aerosol in the user's Scene Manager layer.

Each weather gets an OPAC particle mixture, a particle loading and a relative humidity from its type
(clear, cloudy, rain, storm, snow, fog) and its region (the vanilla CO/FF/MA/RE/SN/TU/VT suffixes and a
few named places). Physical Sky's own OPAC table (src/Features/PhysicalSky/AerosolData.inl) turns those
into the seven coefficients the scene layer stores: aerosolScatter xyz, aerosolAbsorption xyz and
aerosolPhaseG, evaluated exactly as Aerosol::Evaluate does.

The aerosol is the haze: dry particles and the water they take up below saturation. Fog droplets,
rain and snow are not OPAC aerosol; Exponential Height Fog and the precipitation carry those.

Usage:
  python tools/scene_weather_aerosols.py --weathers build/weathers-export.jsonl \
      --scene <SceneManager.json> --settings <SettingsUser.json> --out <new SceneManager.json>
"""

import argparse
import json
import math
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from scene_weather_archetypes import read_weathers  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "src/Features/PhysicalSky/AerosolData.inl"
TYPES = {"continental": 0, "marine": 1, "urban": 2, "desert": 3}  # AerosolData.inl sample order
PERIODS = ("Dawn", "Sunrise", "Day", "Sunset", "Dusk", "Night")
KOSCHMIEDER = 3.912  # visual range for a 2% contrast threshold, divided by extinction

# Inland Skyrim air: OPAC continental background. Loading x RH% per weather type.
# Rain and storms wash particles out; fog forms in still, saturated air; cold snow air is clean.
CONDITIONS = {
    "clear": (1.0, 50.0),
    "cloudy": (1.0, 70.0),
    "rain": (0.7, 95.0),
    "storm": (0.6, 97.0),
    "snow": (0.5, 90.0),
    "fog": (1.0, 99.0),
}
# Region suffix -> (mixture, loading factor, RH offset).
REGIONS = {
    "": ("continental", 1.0, 0.0),
    "TU": ("continental", 1.0, -5.0),  # Whiterun tundra: dry grassland
    "RE": ("continental", 0.8, -5.0),  # the Reach: dry rock and mountains
    "FF": ("continental", 1.5, 5.0),  # the Rift: forest organics make the blue autumn haze
    "MA": ("continental", 1.2, 15.0),  # Hjaalmarch marsh: standing water
    "VT": ("continental", 1.5, 10.0),  # Eastmarch hot springs: geothermal sulfate and steam
    "SN": ("continental", 0.5, 10.0),  # snowfields: cold, very clean air
    "FV": ("continental", 0.4, 10.0),  # Forgotten Vale: high glacial valley
    "CO": ("marine", 0.8, 15.0),  # Sea of Ghosts coast: sea salt
}
# Saturation only in fog (99% is the top of OPAC's table); elsewhere the haze stops short of
# activating into droplets.
RH_CAP = {"fog": 99.0}
RH_CAP_DEFAULT = 97.0

# Weathers whose name says more than their flags. Value: (type, region) or a full (mixture, loading, RH).
NAMED = {
    "FallowstoneClearSN": ("clear", "SN"),
    "SkuldafnCloudy": ("cloudy", "SN"),
    "Lux_WeatherCloudySN": ("cloudy", "SN"),
    "RiftenOvercastFog": ("fog", "FF"),
    "KarthspireRedoubtFog": ("fog", "RE"),
    "USKP_SkyhavenTempleEntranceOvercastRainRE": ("rain", "RE"),
    "USKP_SkyhavenTempleEntranceOvercastRainRE_COPY": ("rain", "RE"),
    "LastendellMidwoodIsle": ("clear", "CO"),  # an island
    "WyrmstoothClear": ("clear", "CO"),  # an island in the Sea of Ghosts
    "WyrmstoothFog": ("fog", "CO"),
    "WyrmstoothThickFog": ("fog", "CO"),
    "WyrmstoothStormFog": ("marine", 2.0, 99.0),  # gale-driven sea spray in fog
    # Red Mountain ash is mineral: OPAC desert dust stands in for it.
    "DLC02VolcanicAsh01": ("desert", 1.0, 60.0),
    "DLC02VolcanicAsh01_A": ("desert", 1.0, 60.0),
    "DLC02VolcanicAsh02": ("desert", 1.0, 60.0),
    "DLC02VolcanicAsh02_A": ("desert", 1.0, 60.0),
    "DLC02VolcanicAshTundra01": ("desert", 0.5, 60.0),
    "DLC02VolcanicAshTundra01_A": ("desert", 0.5, 60.0),
    "DLC02VolcanicAshStorm01": ("desert", 4.0, 50.0),
    "DLC02VolcanicAshStormDUPLICATE002": ("desert", 4.0, 50.0),
    # Battle smoke: OPAC urban (soot and sulfate) is the nearest mixture.
    "SkyrimOvercastWar": ("urban", 0.4, 80.0),
}
SUFFIX = re.compile(r"^(?:DLC1_)?Skyrim(?:Clear|Cloudy|OvercastRain|StormRain|Fog|OvercastSnow|StormSnow)(CO|FF|MA|RE|SN|TU|VT|FV)?(?:_A)?$")


def f32(value: float) -> float:
    return struct.unpack("f", struct.pack("f", value))[0]


def read_table(path: Path):
    text = path.read_text(encoding="utf-8")
    levels = [float(v) for v in re.search(r"humidityLevels\[\] = \{([^}]*)\}", text).group(1).replace("f", "").split(",")]
    rows = re.findall(r"\{ \{ ([^}]*) \}, \{ ([^}]*) \}, ([-0-9.e]+)f \}", text)
    samples = [[None] * len(levels) for _ in TYPES]
    for index, (scatter, absorption, moment) in enumerate(rows):
        vec = lambda s: [float(v) for v in s.replace("f", "").split(",")]
        samples[index // len(levels)][index % len(levels)] = (vec(scatter), vec(absorption), float(moment))
    if any(s is None for row in samples for s in row):
        sys.exit(f"could not read every sample from {path}")
    return levels, samples


def mean_cosine(g: float) -> float:
    return 3.0 * g * (4.0 + g * g) / (5.0 * (2.0 + g * g))


def phase_g(moment: float) -> float:
    lower, upper = -0.999, 0.999
    for _ in range(24):
        g = (lower + upper) * 0.5
        if mean_cosine(g) < moment:
            lower = g
        else:
            upper = g
    return (lower + upper) * 0.5


def evaluate(table, mixture: str, loading: float, humidity: float):
    """Aerosol::Evaluate: scatter, absorption, phase g."""
    levels, samples = table
    loading = min(max(loading, 0.0), 10.0)
    humidity = min(max(humidity, 0.0), 99.0)
    upper = 1
    while upper < len(levels) - 1 and humidity > levels[upper]:
        upper += 1
    lo, hi = samples[TYPES[mixture]][upper - 1], samples[TYPES[mixture]][upper]
    t = (humidity - levels[upper - 1]) / (levels[upper] - levels[upper - 1])
    scatter = [a * (1 - t) + b * t for a, b in zip(lo[0], hi[0])]
    absorption = [a * (1 - t) + b * t for a, b in zip(lo[1], hi[1])]
    moment = lo[2] + (hi[2] - lo[2]) * t
    return [v * loading for v in scatter], [v * loading for v in absorption], phase_g(moment / scatter[1])


def recipe(editor_id: str, weather_type: str):
    """(mixture, loading, RH, note) for one weather."""
    named = NAMED.get(editor_id)
    if named and len(named) == 3:
        return (*named, "named")
    if named:
        weather_type, region = named
    else:
        match = SUFFIX.match(editor_id)
        region = (match.group(1) or "") if match else ""
    mixture, factor, offset = REGIONS[region]
    loading, humidity = CONDITIONS[weather_type]
    # Fog is saturated air wherever it forms, so a region's dryness only moves the other types.
    humidity = humidity if weather_type in RH_CAP else min(humidity + offset, RH_CAP_DEFAULT)
    return mixture, loading * factor, humidity, f"{weather_type} {region or '-'}"


AEROSOL = {("aerosolScatter",), ("aerosolAbsorption",)}


def is_aerosol(entry: dict) -> bool:
    return entry.get("feature") == "PhysicalSky" and (
        tuple(entry.get("path", [])) in AEROSOL or entry.get("setting") == "aerosolPhaseG")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--weathers", type=Path, required=True)
    parser.add_argument("--scene", type=Path, required=True)
    parser.add_argument("--settings", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.out.resolve() == args.scene.resolve():
        sys.exit("--out must be a new file; swap it in with the game closed")

    table = read_table(DATA)
    weathers = read_weathers(args.weathers)
    scene = json.loads(args.scene.read_text(encoding="utf-8"))
    sky = json.loads(args.settings.read_text(encoding="utf-8")).get("Physical Sky", {})
    base_scatter = sky.get("aerosolScatter", [39.96, 39.96, 39.96])
    base_absorption = sky.get("aerosolAbsorption", [4.44, 4.44, 4.44])
    base_g = sky.get("aerosolPhaseG", 0.8)
    rayleigh_green = sky.get("rayleighScatter", [6.6049, 12.345, 29.413])[1]

    def visibility(scatter, absorption):
        return KOSCHMIEDER / ((scatter[1] + absorption[1] + rayleigh_green) * 1e-3)

    print(f"Base: visibility {visibility(base_scatter, base_absorption):.0f} km\n")
    print(f"{'weather':44} {'recipe':12} {'mixture':11} {'load':>5} {'RH':>4} {'vis km':>7} {'g':>5}")
    written = skipped = 0
    for key, info in sorted(weathers.items(), key=lambda kv: (kv[1]["type"] or "~", kv[1]["editorId"])):
        if info["type"] is None:
            continue
        mixture, loading, humidity, note = recipe(info["editorId"], info["type"])
        scatter, absorption, g = evaluate(table, mixture, loading, humidity)
        scatter, absorption, g = [f32(v) for v in scatter], [f32(v) for v in absorption], f32(g)
        same = all(math.isclose(a, b, rel_tol=1e-5) for a, b in zip(scatter + absorption + [g], base_scatter + base_absorption + [base_g]))
        print(f"{info['editorId'][:44]:44} {note:12} {mixture:11} {loading:5.2f} {humidity:4.0f} {visibility(scatter, absorption):7.0f} {g:5.3f}{'  = Base, inherits' if same else ''}")

        config = scene["weather"].get(key)
        if config is not None:
            config["entries"] = [e for e in config.get("entries", []) if not is_aerosol(e)]
        if same:
            skipped += 1
            continue
        if config is None:
            config = scene["weather"][key] = {"entries": [], "timeOfDayEnabled": False}
        periods = PERIODS if config.get("timeOfDayEnabled") else (None,)
        for period in periods:
            def entry(path, setting, value, original):
                e = {"feature": "PhysicalSky", "originalValue": original}
                if path:
                    e["path"] = [path]
                e["paused"] = False
                if period:
                    e["period"] = period
                e["setting"] = setting
                e["value"] = value
                return e
            for path, values, originals in (("aerosolScatter", scatter, base_scatter), ("aerosolAbsorption", absorption, base_absorption)):
                for axis, value, original in zip("xyz", values, originals):
                    config["entries"].append(entry(path, axis, value, original))
            config["entries"].append(entry(None, "aerosolPhaseG", g, base_g))
        written += 1

    trailing = "\n" if args.scene.read_text(encoding="utf-8").endswith("\n") else ""
    text = json.dumps(scene, indent=2, ensure_ascii=False) + trailing
    json.loads(text)
    args.out.write_text(text, encoding="utf-8", newline="\n")
    print(f"\n{written} weathers given an aerosol, {skipped} equal to Base; wrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
