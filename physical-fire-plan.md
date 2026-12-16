# Physical Fire: plan

A new CS feature that gives fire lights (candles, lamps, lanterns, torches, braziers, campfires, hearths, forges) their real-world intensity, colour temperature and flame size. It ships defaults for the base game, and people tune profiles and rules for their own load order. Every light that no rule matches is left exactly as it is.

## Decisions already made

- **Its own feature.** No changes to Light Limit Fix, Linear Lighting or any other base feature.
- **Linear Lighting stays in charge.** At Point Light Mult 1.0 a matched fire emits its real candela. Raising the slider scales fires the same way Directional Light Mult scales Physical Sky's sun and moons.
- **Fires only.** Most Skyrim lights have no real-world equivalent, so only fires get profiles.

## How a light reaches the screen today

The feature only works with these paths as they stand.

**Lights the game creates.** Light Limit Fix detours the engine's `CreatePointLight` (`src/Features/LightLimitFix.cpp:590`). `SetExtLightData` copies these from the light's `TESObjectLIGH` record:

- inverse-square flag: `data.flags` bit 14;
- Linear flag: bit 15;
- cut-off: `data.fallofExponent`, clamped to 0.01–1;
- size: `data.fov`, where 50 or more means √2;
- the record's FormID.

The engine fills the NiLight's colour (`data.color`), fade and radius from the same record.

**Lights Light Placer creates.** Light Placer builds its own `NiPointLight`. It takes colour, fade, radius, size, cut-off and flags from its JSON, and falls back to the LIGH record named in `"light"` for anything the JSON leaves out. It packs flags, cut-off and the record's FormID into `ambient`, the same overlay Light Limit Fix reads (`LLFCommon::RuntimeLightDataExt`). Every frame it rewrites:

- `fade`: vanilla flicker, fade controller, dimming;
- `diffuse`: colour controller, emittance;
- `radius`: radius controller.

**Shading.** `LightLimitFix::ProcessLight` works out three things:

- the colour, from `LinearLighting::LightColorToWorking`: an sRGB decode unless the Linear flag is set, then sRGB→AP1 if ACEScg is on;
- the fade, multiplied by 4 for inverse-square lights;
- the radius, from `CalculateRadius(fade, cutoff, size)`.

The shader (`Attenuation.hlsli`, `ColorManagement.hlsli` `PointLight`) gives

```text
E [lux] = colour × fade × 4 × 0.8 / d² [m] × π × S        (S = Point Light Mult)
I [cd]  = 3.2 π S × fade × Y(colour)                       (Y = luminance of the working colour)
```

TruePBR materials also get `PBRLightingCompensation`, the same as the sun.

So the feature only has to write a light's **colour, fade, inverse-square flag, size and cut-off**. Light Limit Fix and Linear Lighting do the rest unchanged. Linear Lighting multiplies by π because vanilla light colours describe a white Lambert surface's response. The feature divides that π out of its fade, which makes S = 1 physical.

## Converting existing values to candela

The formula above also works in reverse, so any light's current values convert to candela. That holds for a light record, a Light Placer JSON entry, or a live NiLight.

**Inverse-square lights (exact):**

```text
I [cd] = 3.2 π S × fade × Y(linear colour)
linear colour = SRGBToLinear(color / 255), or color / 255 when the light has the Linear flag
Y = 0.2126 R + 0.7152 G + 0.0722 B   (Rec.709; under ACEScg the AP1 luminance of the converted colour, same value)
```

To hit a target intensity, the inverse is `fade = I / (3.2 π S_ref × Y)` with S_ref = 1. Light Placer's `radius` doesn't matter for these lights, because Light Limit Fix replaces it with the cut-off radius. Size and cut-off map one to one: `size` becomes the flame radius, `cutoff` the cut-off.

**Vanilla linear-falloff lights (no exact answer):**

```text
E(d) = π S × fade × Y × (1 − (d/r)²)^γ      (γ = Linear Lighting's game gamma, 1.6 by default)
```

These don't fall off as 1/d², so no single candela describes them. The closest one number is the strongest point source the light ever matches, `E·d²` at its peak. That peak sits at d² = r² / (1 + γ):

```text
I_eq = f(γ) × π S × fade × Y × r²      f(γ) = (1/(1+γ)) × (γ/(1+γ))^γ, 0.177 at γ = 1.6
                                        (r in metres = radius in game units / 70)
```

Use it to show "about N cd" for these lights, and when converting one to inverse-square.

## Physical model

### Profile: describe the flame, and the candela follows

Artists describe what they can see: the fuel, the flame's size, and whether something blocks part of it. The feature works out the candela from that.

A flame's intensity is its brightness per area times the area it shows:

```text
I [cd] = L [cd/m²] × (π/4 · width · height) × letThrough × 2^trim
```

The area term treats the flame, seen from the side, as an ellipse. A teardrop flame's area is close to that.

| Field | Unit | Use |
|---|---|---|
| fuel | preset | sets brightness and temperature below; editing either switches it to Custom |
| emitter | Flame or Glowing solid | a flame's brightness is entered; a glowing solid's comes from its temperature |
| brightness | cd/m² | for flames: L. For glowing solids it's computed as 0.9 × L_blackbody(T) |
| temperature | K | colour, and the brightness of a glowing solid |
| width, height | cm | the flame as seen from the side, measured on the model |
| letThrough | % | enclosures: lantern glass and frame, hearth walls, brazier bowls |
| trim | EV | an artistic offset from physical, 0 by default; the readout shows the result |
| cutoff | lux at S = 1 | radius where the light ends (advanced) |

Derived and shown live: candela, sphere-light size (the equal-area radius `√(w·h)/2`, which goes into `fov`), lux at 1 m and 3 m at S = 1 and at the current S, "≈ N candles", and a colour swatch.

Rules carry a `flames` count for lights that stand for several flames, such as candelabras and chandeliers. The count multiplies the candela.

**Glowing solids** (forge coals, embers) use Planck's law integrated against the eye's response:

```text
L_bb(T) = 683 ∫ ȳ(λ) B(λ, T) dλ
```

This was checked against the old candela standard: a blackbody at 2,042 K (freezing platinum) gives 60.0 cd/cm².

Brightness rises steeply with temperature, at about 2.7, 140, 650, 2,450 and 7,800 cd/m² for 1,000, 1,200, 1,300, 1,400 and 1,500 K. A forge's temperature slider therefore really does take its coals from dull to blazing. Flames aren't computed this way: candle soot is mostly see-through, at an effective emissivity of about 0.04 at 1,850 K, so a flame's brightness is entered directly.

### Colour from temperature

Clean-room implementation from the paper:

1. Krystek (1985), a rational approximation of the Planckian locus in CIE 1960 uv, valid from 1000 to 15000 K.
2. uv → xy → XYZ (Y = 1) → linear Rec.709, with no chromatic adaptation. That's the same treatment as the sun colour already tuned in Physical Sky.
3. Clamp negative channels. Blue goes slightly negative below about 1800 K, because the reddest flames sit outside the sRGB gamut.
4. Normalise so the largest channel is 1, then encode with `Util::ColorSpace::LinearToSRGB` into the record's 8-bit colour. Linear Lighting decodes it with `SRGBToLinear`.

Check: 2856 K should land on Illuminant A, xy (0.4476, 0.4074).

### Cut-off radius

Light Limit Fix sets the radius where `0.8 · 4 · fade / r²` meets the cut-off. In lux that is `lux_cut = cutoff × π × S × Y(colour)`. Light Limit Fix clamps the record value to 0.01–1, so a profile can cut off between about 0.03·Y·S and 3.1·Y·S lux.

The profile stores lux and converts it, warning when the clamp bites. The cut-off is fixed per light, because Light Limit Fix reads it once when the light is created. Following exposure live would need a Light Limit Fix change, which is out of scope.

### Shipped defaults

Fuel presets. Wax is calibrated so a 1 × 2 cm candle flame comes out at 1.1 cd, the candle the candela is named after. The coals figure is computed. The other flame brightnesses are estimates.

| Fuel | Emitter | Brightness | K |
|---|---|---|---|
| Wax (candle) | flame | 7,000 cd/m² | 1,850 |
| Oil (wick lamp) | flame | 7,000 cd/m² (est.) | 1,900 |
| Pitch / resin (torch) | flame | 1,500 cd/m² (est.) | 1,700 |
| Wood | flame | 1,000 cd/m² (est.) | 1,600 |
| Coals | glowing solid | from T: ~590 cd/m² at 1,300 K | 1,300 |

Wood and pitch flames are far dimmer per area than a candle's, because their soot burns cooler (the deeper orange colour shows it):
- A candle's soot is near 1,900 K and only about 4% opaque.
- A wood fire's luminous soot is nearer 1,400–1,500 K. Even fully opaque, that is only 2,450–7,800 cd/m², and a fire's flame envelope is patchy rather than solid.

About 1,000 cd/m² averaged over the envelope is the estimate, with a plausible range of 300–2,000. There is one secondhand measurement of a campfire: 3 lux at 2 m, which is about 12 cd. That puts the low end of the range in play, but the fire's size wasn't given. Big fires are optically thicker, which pushes them up the range.

Profiles built from those:

| Profile | Fuel | Flame w × h | Let through | → cd | Sphere size |
|---|---|---|---|---|---|
| Candle | wax | 1 × 2 cm | 100% | 1.1 | 0.7 cm |
| Oil lamp | oil | 1.5 × 3 cm | 100% | 2.5 | 1.1 cm |
| Lantern | oil | 1.5 × 3 cm | 80% | 2.0 | 1.1 cm |
| Torch | pitch | 8 × 20 cm | 100% | 19 | 6.3 cm |
| Brazier | wood | 20 × 25 cm | 90% | 35 | 11 cm |
| Campfire | wood | 35 × 45 cm | 100% | 124 | 20 cm |
| Hearth | wood | 40 × 40 cm | 60% | 75 | 20 cm |
| Bonfire | wood | 3.5 × 4.5 m | 100% | 12,400 | 2 m |
| Forge | coals, 1,300 K | 60 × 30 cm bed | 100% | 83 | 21 cm |

The forge's coals at 1,300 K are dim per area. With bellows, 1,400 K gives about 310 cd.

**Bonfire**, measured from `Clutter\Giant\GiantCampfire01Burning.nif` at scale 1.0 (70 units = 1 m):
- The log pile is 4.3 × 4.0 m and 4.3 m tall, inside a stone ring 9 m across.
- Eight flame emitters sit 1.1–3.6 m up, within about 1.3 m of the centre. Their particles are 0.8–1.1 m in radius and rise about 0.7 m over their life.
- So the flame runs from about 0.5 m to 5 m high and about 3.5 m wide. The glow card tops out at 4.5 m and the heat-haze card at 5.2 m.

By Heskestad's flame-height correlation, 4.5 m flames on a 4 m base are a fire of about 8 MW, a festival-sized bonfire.

Placed giant camp fires are scaled 0.22–1.0 in the base game, mostly 0.55–0.9, and mods go up to 1.45. Flame area, and so candela, goes with scale squared: a 0.66 fire is about 5,400 cd. A light record doesn't know the scale of the fire next to it. For a Light Placer light attached to the mesh, whether it follows the reference's scale needs checking. If it does, the converter can scale candela by scale².

## Feature layout

Follow `docs/new-feature-template/` and register the feature in `src/Globals.h`, `src/Globals.cpp` and `src/Feature.cpp`. It has no shaders, so it uses the CPU-only layout that Sky Sync and Interior Sun use.

- `src/Features/PhysicalFire.h/.cpp`: the feature, settings, UI, Debug section.
- `src/Features/PhysicalFire/Planckian.h/.cpp`: temperature → linear colour, and blackbody luminance for glowing solids.
- `src/Features/PhysicalFire/Profiles.h/.cpp`: loading profiles and rules, resolving matches.
- `features/Physical Fire/CORE` and `features/Physical Fire/Shaders/Features/PhysicalFire.ini`: `Version = 0-1-0`, `Alpha = True`.
- Data, following Detail Maps' `Data\Shaders\DetailMaps\Rules`:
  - `Data\Shaders\PhysicalFire\Profiles\*.json`: the shipped `Default.json` plus anyone's own.
  - `Data\Shaders\PhysicalFire\Rules\*.json`: the shipped `Skyrim.json` (base game and DLC records) plus per-mod files from users and mod authors.

Rule format:

```json
{ "rules": [
  { "lights": ["0x012345~Skyrim.esm", "DefaultCandleLight01", "Candle*"], "profile": "Candle" },
  { "lights": ["Chandelier*"], "profile": "Candle", "flames": 8 }
] }
```

- Lights match by the project's portable form ID (`0xLOCAL~Plugin.esp`), an exact editor ID, or an editor ID with `*` and `?` wildcards, through `Util::GetFormEditorID`. TESObjectLIGH doesn't keep its editor ID, so `EditorIDCache` now records LIGH editor IDs too.
- Spotlights (`kSpotlight`, `kSpotShadow`) keep their record FOV, because for them it's the cone angle. Light Limit Fix then uses its default √2 m size, which softens them within about 2 m.
- Files load in sorted order and later rules win, as in Detail Maps.
- An unknown profile or record is logged and skipped. Malformed files must never crash the game.

## Phases

### Phase 0: confirm the risky assumptions

- **Stealth.** Light Limit Fix's `BSLight_GetLuminance` hook (`LightLimitFix.cpp:677`) gives the engine a light level from colour × fade × 4 × attenuation, which probably feeds stealth detection. Physical big fires have 10–100× vanilla's fade, so check the stealth eye next to a campfire. If it changes noticeably, write it down. A fix would need Light Limit Fix, so it would be a request to its owners rather than part of this feature.
- **Editor IDs.** Confirm editor IDs resolve for LIGH records at `DataLoaded`.
- **Light Placer inheritance.** Confirm Light Placer reads the record's colour and fade when it creates a light rather than at load time, so record edits reach Light Placer lights that inherit them.

### Phase 1: records (the bulk)

1. Load profiles and rules. Resolve every rule to LIGH records at `DataLoaded`.
2. For each matched record, keep its original data, then write:
   - `data.color`;
   - `fade`;
   - `data.flags |= kInverseSquare`;
   - `data.fov` = flame radius;
   - `data.fallofExponent` = cut-off.
3. Disabling the feature, or Linear Lighting being inactive, restores the originals. Physical units mean nothing without Linear Lighting.
4. Editing a profile re-applies it to the records on the game thread. Lights that already exist keep their old values until their cell reloads, and the UI says so.
5. What still works:
   - **Flicker:** the engine and Light Placer flicker around the record's fade, so flicker carries over.
   - **Linear Lighting:** the Point Light Mult slider scales the result through the shader as before.
   - **Light Editor:** its per-light overrides apply after this, inside `ProcessLight`, so they still win.
6. Settings:
   - the enable toggle;
   - per-profile values the user changed, saved over the file defaults (a Reset button returns to the file);
   - nothing per-light.
7. UI (`DrawSettings`):
   - a profile editor: a fuel preset, flame width and height, let-through, trim and cut-off, with the candela, sphere size, lux at 1 m and 3 m, "≈ N candles" and a colour swatch updating live;
   - an "estimate" marker on guessed values;
   - the Point Light Mult currently in effect, with a note that 1.0 is physical.

   Strings go through `T()` with `feature.physical_fire.*` keys. Use `Util::Button`, `ThemeManager` spacing and RAII guards.
8. Debug section (`Util::DebugSection`):
   - matched record count per profile, and rules that matched nothing;
   - the fires near the camera: record, profile, cd, radius and lux at the camera.

   The lux readout is how the formula above gets checked in game.

### Phase 2: Light Placer lights that set their own values

Light Placer configs often give colour and fade explicitly, so record edits never reach those lights. The conversion above gives each one an exact current intensity, so the gap to its profile is a single ratio, `I_target / I_current`.

**Chosen: a converter, with nothing done per frame.**

- **The Convert button** (in the feature's settings) reads every Light Placer config and finds the fire entries by the same rules. It writes converted copies with:
  - `fade` scaled to the profile's candela;
  - optionally `color` from the profile's temperature;
  - `size`, `cutoff` and the InverseSquare flag.

  Non-fire entries are copied unchanged.
- **Output.** It writes to a new folder under `SKSE\Plugins\CommunityShaders\PhysicalFire\Output\` with the same relative paths (`LightPlacer\<mod>\<file>.json`). The user makes that into a mod and places it after the source mods. In the mod manager it then replaces the originals at the same paths, so lights aren't duplicated.
  - It never writes into an existing Light Placer path. Under MO2, writing to a file that already exists changes the source mod's own file.
  - It never writes a second copy at a new path, which Light Placer would load as extra lights.
- **Launch check, like Unified Water's cache.** The converter records a hash of the source configs and profiles. At launch the feature re-hashes them and shows a warning in its settings when the converted output is stale: a source mod was updated, or a profile was changed. Point Light Mult isn't part of the hash, because S is applied in the shader and the fades don't depend on it.
- **Re-running.** Conversion sets absolute candela, so converting already-converted files gives the same result, and re-running is always safe. Once the converted mod hides the originals, the game can no longer see the originals change. The launch check therefore compares what's visible against the manifest the converter wrote, which catches profile edits and files it didn't produce.
- **Cost.** Light Placer reads the converted values at startup like any config. Physical Fire then does nothing per frame, and there's no timing or render/game thread question to solve.

The Debug section shows the candela of every light near the camera, matched or not. That is the tuning readout.

### Phase 3: flame brightness (guidance, no code)

Linear Lighting's Fire Effect Mult is global (`Effect.hlsl:968`), and fire effect shaders don't know which light they belong to. In this unit system a pixel value is luminance in cd/m². The fuel brightness in the profiles is the target, but one global multiplier can't match both a candle (7,000 cd/m²) and a wood fire (1,000 cd/m²). Wood fires are most of what's on screen, so with flame textures peaking near 1, Fire Effect Mult ≈ 10³ makes them agree with the light they cast. Candle flames then read dim unless their meshes' own emissive multiples carry the difference. Write this down, and optionally show it in the Debug section.

## Outside the feature (for the person tuning)

- **Exposure.** Candlelit interiors are 1–50 lux, against about 120,000 lux for direct sun. Auto exposure has to reach EV100 ≈ 0–2 indoors.
- **Point Light Mult.** Today's values in the thousands exist only because exposure can't go that low. They come back toward 1 once it can.
- **Big moons.** With a 500-lux Masser, outdoor fires at night look like fires at dusk. That's correct for a moon that size.

## Verification

- Compile check with `./BuildDevFast.bat`. Release build before any deploy.
- Unit check of the Planckian colour at 1000, 1850, 2856 and 6504 K.
- In game:
  - a single candle in an empty interior reads 1 lux at 1 m in the Debug section at S = 1;
  - doubling Point Light Mult doubles the reading;
  - turning the feature off restores vanilla values after a cell reload;
  - a Light Placer light that inherits from its record picks the values up;
  - the stealth eye near a campfire;
  - light count and frame time at night near several big fires.
- `python tools/check-hardcoded-ui-strings.py --check`, `extract-i18n` and `sort-i18n`, and `tools/check-debug-sections.py`.

## Open questions

1. The name: "Physical Fire" for now.
2. Whether it ships as CORE (in the main download, disabled by default while Alpha) or as a separate download.
3. Decided: Light Placer lights go through the converter, with no per-frame rescaling.
4. Building `Rules/Skyrim.json` means listing the fire LIGH records in Skyrim.esm and the DLC (base game only, not anyone's load order). Do this when implementation starts.
