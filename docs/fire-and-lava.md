# Fire, gas and lava: the fixes and the fire sliders

For players: open the in-game menu (Insert, or L3 + R3 on a controller), page **Display**, section **Fire and wind**.
The rest of this page is for developers.

## The fire sliders

They apply at once, are saved in `lbppc.ini`, and change only how fire and smoke look on your PC.

| Slider | Default | Range | `lbppc.ini` | What it changes |
|---|---|---|---|---|
| Fire and smoke speed | 0.60x | 0.25 to 2 | `fire_speed` | How fast it all moves, gas and smoke too (the game's `FlipDT`, the time one simulation step covers) |
| Wind on fire | 0.00 | -2 to 2 | `fire_wind` | Pushes flames left (-) or right (+); 1 is as strong as gravity. Not in the game |
| Flame rise | 0.40x | 0 to 2 | `fire_rise` | How hard heat lifts the flames (the buoyancy k2 in the grid update) |
| Flame cooling | 1.01x | 0.25 to 4 | `fire_cooling` | How quickly flames lose their heat (the grid update's 2.92) |
| Flame length | 0.90x | 0.1 to 2 | `fire_length` | How long each bit of flame lasts (the game's `FireLife`) |
| Amount of fire | 0.60x | 0.1 to 2 | `fire_amount` | Thick or thin flames (the game's `FireDensity`) |
| Fire brightness | 1.00x | 0 to 2 | `fire_brightness` | How strongly flames are drawn (the game's `FireAlpha`) |

- 1.00x is the game's own value, and so is wind 0.
- **LBPPC's fire** sets the defaults above. **The game's own fire** sets every slider to 1.00x and the wind to 0.
- **Use my fire settings** (`fire_tuning`) off shows the game's own values, to compare; the sliders keep theirs.
- After a change, give a fire about ten seconds to settle.

The defaults were tuned by eye, because with the game's own values flames here grew taller than on the PS4. That was
before all three of the simulation's grids came back (see below), so the game's own values may look right now. Not
checked yet.
The sliders need the simulation steps on the CPU (`LBPPC_FLUID_CPU`, on by default). Code: `ApplyFireSettings` and
`PushFire` in `gpu/shadps4/video_core/renderer_vulkan/lbppc_fluid_cpu.cpp`; defaults: `FireDefaults` in
`gpu/shim/bbport_settings.h`.

## Lava and coal that flickered at 60 fps

At 60 fps and above, burning materials (lava, coal) were missing from many of the extra frames: 57 % of them in Fire
Pit. The game draws them in a job on a worker thread. In an extra frame the list of visible things is shown only while
the main thread draws, so a job that started a little later found the list empty and drew nothing.

Now that job gets its own copy of the list, made right after the frame's culling (Fire Pit: missing from 0 of 3,535
extra frames). Code: `src/runtime_lbp3_paint_list.h`. `LBPPC_LAVA_FIX=0` turns it off.

## Fire and gas blown about at random (#43)

The fire and gas simulation reads three small grids that the graphics card writes: a 64 x 32 x 16 volume with the wind,
and two 64 x 512 images. `run.py` turns linear image readbacks off for speed (`BB_READBACK_LINEAR=0`), so they never came
back, and the simulation read whatever bytes the memory held before. The wind alone had about 25,900 of its 32,768
cells set where nothing blew.

Now all three come back while the simulation runs, until a second after its last step. In other levels they stay off,
because each copy there would make the game wait. This is rexyness's fix from
[emurphy04/LBPPC#120](https://github.com/emurphy04/LBPPC/pull/120). Code: `IsLiveFluidGrid` in
`gpu/shadps4/video_core/texture_cache/texture_cache.cpp`.

## Gas floats

Also from #120: the game's own `GasTemperature` (0.12 a step) lifts gas a little less than gravity pulls it down (0.125),
so gas sank. It is now 0.15, and gas stays around its material. This is a choice, not the original look, and has no
switch; the menu's **The game's own fire** does not change it. Code: `gas_float_thread` in `src/probe.c`.
