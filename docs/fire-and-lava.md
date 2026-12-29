# Fire, gas and lava: what was wrong and how it was fixed

Fire uses the game's own values. (A build before the first public Linux 0.2.1 had sliders for it. They made up for
flames that grew too tall, and were taken out once the grids below came back: with them, the game's own fire looks
right.)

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
cells set where nothing blew. Flames leaned, spread, and grew far taller than on the PS4.

Now all three come back while the simulation runs, until a second after its last step. In other levels they stay off,
because each copy there would make the game wait. This is rexyness's fix from
[emurphy04/LBPPC#120](https://github.com/emurphy04/LBPPC/pull/120). Code: `IsLiveFluidGrid` in
`gpu/shadps4/video_core/texture_cache/texture_cache.cpp`.

## Gas floats

Also from #120: the game's own `GasTemperature` (0.12 a step) lifts gas a little less than gravity pulls it down (0.125),
so gas sank. It is now 0.15, and gas stays around its material. This is a choice, not the original look, and has no
switch. Code: `gas_float_thread` in `src/probe.c`.
