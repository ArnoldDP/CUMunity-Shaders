# Candela Converter: plan

Physical Fire, renamed and simplified (2026-12-13). The aim is a tool people tune to taste, not forced realism. The longer-term goal is interiors lit without the game's ambient, as exteriors already are.

## Design

**Every inverse-square light**
- Every inverse-square light in the scene takes four global multipliers: brightness, colour temperature, size and cut-off. That covers ISL Helper's records, Light Placer configs, and lights from any other mod.
- Lights without the inverse-square flag are left alone, and so are negative lights.

**Fire profiles (optional)**
- There is a toggle, on by default. While it's on, fires a rules file matches take their profile's real-world values and ignore the multipliers.
- While it's off, those fires take the multipliers like every other light.

**Blacklist**
- A setting that lists editor IDs (with wildcards), form IDs, or mesh paths ending in `.nif`.
- Blacklisted lights keep their mod's values: no profile and no multipliers.
- The Debug section's list of nearby lights has a Blacklist button on each row.

**Spotlights**
- These come from Light Placer configs: the `Shadow` and `InverseSquare` flags, plus a light record flagged Spot Shadow.
- After that they are ordinary inverse-square lights.

## How the multipliers are applied

Each frame, in Prepass, right before Light Limit Fix gathers the lights:

1. **Brightness:** goes into the light's colour (on the linear colour, re-encoded to sRGB unless the light has the Linear flag), and divides its cut-off. Light Limit Fix then shades and sizes the light as if its fade carried the gain.
2. **Fade:** stays the source's, so the race with Light Placer and the engine (which write the fade from the game thread) can't come back.
3. **Temperature:** the colour temperature is estimated from the light's colour (McCamy) and moved along the Planckian locus. Its offset from the locus is kept, so tinted lights stay tinted, and its luminance is restored.
   - Lights bluer than 15,000 K sit at the top of the range, so raising the temperature leaves them as they are.
4. **Cut-off:** a light's own cut-off of exactly 1 means Light Limit Fix's default, which is 0.05, or 0.022 for shadow casters. That is the value the multiplier works from.
5. **Size:** clamped to 0.01–50, the same range Light Limit Fix and Light Placer use.

## Not yet checked in game

- **Record lights:** the engine is not expected to rewrite their colour every frame. If it does, they would blink the way Light Placer fires did before the fold.
- **Spotlights:** whether they reach Light Limit Fix's inverse-square path, which is gated on the engine's point-light flag.
- **Cost:** with every light converted. The CandelaConverter::SceneLights row in the performance overlay shows it.

## Later

- **Windows and fill lights:** window lights that follow the outdoor light, and fill lights switched off where GI covers them. Both are dropped from this version and can be blacklisted or tuned with the multipliers for now.
- **Exposure:** it has to reach EV100 ≈ 0–2 before Radiance Cascades' Interior Ambient can go to 0.
