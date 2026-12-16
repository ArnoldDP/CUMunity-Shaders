# Water reflection redo: plan

## Where it stands

The problem is off-screen reflections. The screen trace stops where the reflected ray leaves the screen or finds no depth. Behind it is a cubemap blend that doesn't match what the trace showed, so a hard jagged edge appears.

What the audit and the in-game tests found:

- **The probe-lit correction fixes the colour mismatch.** Keep it.
- **The game's reflection cubemap is a real off-screen source.** This is `CubeMapTex`, t3.
  - It is rendered at the camera, refreshed about once a second, 256 x 256 per face.
  - It holds LOD terrain, LOD trees and LOD objects, as the `[Water]` INI flags allow (`bReflectLODObjects=1` adds distant objects), plus sky.
  - It shows distant mountains, but no objects from the loaded cells around the camera.
  - It is also low resolution, so on calm water its texels show as stair-steps.
- **Today's blend hides that cubemap.** A raw-cubemap test showed the mountains that the current reflection replaces with plain sky. The blend has three parts: Skylighting's sky estimate mixing in the sky-less Dynamic Cubemap, the 1024-unit fade, and Dynamic Cubemaps filling its gaps from blurred mips.
- **The old planar reflection is gone.** `ReflectionTex` (t0) is not rendered in SE: the test showed black or no change. `bForceHighDetailReflections` adds nothing visible.
- **Ivy's fork** (ItzIvy05/luma-shaders) has the upstream reflection code and nothing to port.

## Now: Physical Water only, no voxels

1. **Open water.** Use the trace first, then the game's reflection cubemap with the probe correction. Drop the Skylighting weighting and the blur fill that hide the cubemap. Read the cubemap at a mip that softens its texels on calm water.
2. **Handover.** Make the change from trace to cubemap gradual, so no hard edge is left where the trace stops.
3. **Recently seen objects.** Where the Dynamic Cubemap really saw a surface, use it ahead of the game's cubemap, so trees just off screen still reflect.

## Later: off-screen objects from the voxel scene

This waits for Bottle's voxel clipmap (InTheBottle/Bottled-Shaders, branch `voxel`, not merged).

- On a trace miss, march the reflected ray through the voxels to find what it hits. Colour the hit from the frame, then a cubemap that stored the distance and agrees with it, then the voxel's own light. Rays that hit nothing get the sky.
- Cover becomes something the ray finds, so the probe correction and any sky visibility estimate drop out.
- Storing distance alongside the cubemaps is its own piece of work. It makes their colours usable for voxel hits.

## Water Customization stays

Water Customization is kept. Where Physical Water takes a setting over, the slider is disabled while Physical Water is loaded, with a tooltip line saying why.

| Setting | Under Physical Water |
|---|---|
| Refraction Amount | Disabled: the view bends by Snell's law |
| Fresnel Min, Fresnel Max | Disabled: water's own Fresnel |
| Caustics Strength, Color Dispersion | Disabled while Physical Water's Caustics are on |
| Parallax Strength, Quality | Disabled: Physical Water draws no parallax |
| Brightness, Reflection Amount, Sun Specular Multiplier, Wave Amplitude | Still applied |
| Traced Reflections, Probe-Lit Cubemap Fallback | Still applied |
| Muddiness | Still applied to water types without an optics preset |
| Caustics Tiling, Speed | Still pace Water Effects' underwater view |
