# Local changes to gpu/third_party/fsr-vulkan

The submodule points at upstream FireBurn/FSR-Vulkan (`c64f093`). `build.sh` applies the
patches here to its working tree when they are not applied yet:

- `0001-...`: `BB_FSR4_PROFILE` (GPU time per FSR 4 pass) and `BB_FSR4_STATS` (driver
  statistics of each pass) in the FSR 4 v07 provider.
- `0002-...`: `#include <mutex>` in the FFX Vulkan backend; libc++ (the Windows MSYS2 CLANG64
  build) does not include it transitively.
- `0003-...`: FSR 3.1 frame generation tells the bridge which frame its jobs belong to and
  retires that frame with the imported views. Without it every constant buffer and descriptor
  set the bridge made (one allocation each, per generated frame) was kept until the context
  was destroyed: video memory grew by about 60 MiB a second until the device was lost.
- `0004-...`: the FSR 3.1 bridge records a memory barrier before each compute pass. It ordered
  only layout changes, so passes that read images left in GENERAL and every UAV buffer raced
  the passes that wrote them: the optical flow's scene-change test read half-written histograms
  and reported a new scene nearly every frame (0.40-0.74 on a still picture, threshold 0.45), and
  frame interpolation then showed the current frame instead of an in-between one (median 0.002
  with the barrier). `LBPPC_FSR3_BRIDGE_BARRIERS=0` leaves it out.
- `0005-...`: diagnostics, off by default: `LBPPC_FSR3_SCD_LOG=1` prints the scene-change value
  and history every 30th frame and the optical flow's mean vector length; `LBPPC_FSR3_FI_FLAGS`
  sets frame interpolation's context flags (1 = depth inverted fails to create today).
  `LBPPC_FSR3_FI_DISPATCH_FLAGS` sets its dispatch flags (1 tear lines, 2 reset and scene-change bars).
