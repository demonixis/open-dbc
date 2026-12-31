# Desktop VR

VR uses OpenXR 1.1 through SDL_GPU: native Metal (`XR_KHR_metal_enable`, MSL) on
macOS with Vulkan (`XR_KHR_vulkan_enable2`, SPIR-V) fallback, and Vulkan on
Windows and Linux. The runtime must support primary stereo and opaque
composition; `XR_RUNTIME_JSON`, when set, must name a valid runtime manifest.
The OpenXR loader ships next to the executable. Programs that use no VR form
keep the normal flat backend.

## BASIC forms

Available in `dbpro`; Classic reports them as unavailable.

| Form | Contract |
| --- | --- |
| `SET VR ENABLED mode` | `0` off (default), `1` on if supported |
| `SET TRACKING SPACE mode` | `0` LOCAL (default), `1` LOCAL_FLOOR, `2` STAGE |
| `RECENTER VR CAMERA` | Cancel head yaw and horizontal offset |
| `GET VR CONTROLLER POSITION hand, vectorId` | Grip world position |
| `GET VR CONTROLLER ROTATION hand, vectorId` | Grip pitch/yaw/roll, degrees |
| `GET VR HEAD POSITION vectorId` | Head world position |
| `GET VR ROTATION vectorId` | Head pitch/yaw/roll, degrees |
| `IS VR CONTROLLER TRACKED(hand)` | `1` if the grip is tracked |
| `IS VR HEAD TRACKED()` | `1` if the head is tracked |
| `IS VR SUPPORTED()` | Loader, runtime, headset and graphics binding found at startup |
| `IS VR ENABLED()` | Session active |
| `SET VR PREVIEW MODE mode` | Window mirror: `0` both eyes (default), `1` left, `2` right |
| `SET VR CAMERA HEIGHT height` / `GET VR CAMERA HEIGHT()` | Extra height in metres (default `0`) |

Hands are `0` left and `1` right. `GET` forms create or replace a Vector3, read
with `X VECTOR3`, `Y VECTOR3`, `Z VECTOR3`.

## Rendering pipeline

- **Single-pass stereo multiview**: Uses a 2-layer `2D_ARRAY` OpenXR swapchain,
  conservative dual-eye frustum union culling, and `view_mask = 0x3` (Vulkan
  `VK_KHR_multiview` / Metal Vertex Amplification) for 3D geometry, reflections,
  shadow volumes and HUD in one scene build and upload. Automatically falls back
  to 2-pass stereo when the hardware/runtime lacks multiview or layered
  swapchains, eyes have unequal dimensions, or a frame uses custom `LOAD EFFECT`
  shaders.
- **Transient attachments & MSAA**: Uses 2-layer memoryless transient depth (and
  optional 2x/4x transient MSAA resolving directly to the stereo target) when
  single-pass; lazily allocates storable depth only for shadows or reflections.
- **Foveated rendering**: Supports native `XR_FB_foveation_vulkan`, app-owned
  Vulkan FDM/FSR density maps (with subsampled unpack when supported), and
  Apple Metal `MTLRasterizationRateMap` (with piecewise-linear segmented
  unpack). Dynamic foveation (`auto`) adjusts level from GPU command-buffer
  timings against `predictedDisplayPeriod`.
- **Application SpaceWarp (`XR_FB_space_warp`)**: When exposed by the runtime,
  renders a 2-layer multiview `R16G16B16A16_FLOAT` NDC motion-vector and
  Standard-Z `[0, 1]` depth pass covering rigid GPU meshes, static terrains,
  dynamic/skinned CPU objects and sky, flagging `FRAME_SKIP_BIT` across
  discontinuities (recenter, space change, first frame) and disabling safely if
  rejected by `xrEndFrame`.
- **Runtime optimizations**: Bounds GPU work to 2 in-flight frames before
  `xrWaitFrame`, requests `XR_EXT_performance_settings` sustained-high/boost
  clocks on READY/FOCUSED, tracks `XR_FB_display_refresh_rate`, applies
  `XR_FB_composition_layer_settings` normal sharpening (auto-disabled if
  rejected), composes the desktop mirror in one pass, and skips mirror work
  while the desktop window is minimized/hidden.

## Environment overrides

| Variable | Values |
| --- | --- |
| `OPENDBC_VR_MULTIVIEW` | `0` or `1` (default `1` when supported) |
| `OPENDBC_VR_FOVEATION` | `off`, `low`, `medium`, `high`, `auto` (default `auto`) |
| `OPENDBC_VR_SPACEWARP` | `0` or `1` (default `1` when runtime exposes `XR_FB_space_warp`) |
| `OPENDBC_VR_MSAA` | `1`, `2`, `4` (default `1`) |
| `OPENDBC_VR_REFRESH_RATE` | Target refresh rate in Hz (selects closest supported rate) |

## Behaviour

- One unit is one metre; +X right, +Y up, +Z forward.
- The current camera moves the player: world pose = camera × height × recenter
  × tracked pose. Camera position and angle queries ignore tracking.
- Before the first sample, poses are zero. When tracking is lost, the last pose
  is kept and the tracked query returns `0`.
- Changing the tracking space resets the recenter. An unavailable STAGE keeps
  the previous space and logs a warning.
- Recentering needs a valid head pose. LOCAL also cancels height; LOCAL_FLOOR
  and STAGE keep it.
- If VR cannot start, the program runs flat and `IS VR ENABLED()` stays `0`.
- Screen capture returns the last mirror image (black before the first one).

## Example

```bash
opendbc run examples/open-dbc/vr_tracking.dba --dialect dbpro
```

V toggles VR, R recenters, T cycles the tracking space, P the preview, H/J
change the height, arrows move the camera, Escape quits.

## Status

Automated tests verify single-pass multiview, Metal Vertex Amplification,
`MTLRasterizationRateMap` unpack, transient depth/MSAA, SpaceWarp motion-vector
readback, and OpenXR lifecycle/fallbacks on headless macOS Metal and simulated
OpenXR runtimes. Real headset hardware, Vulkan OpenXR runtimes, Windows, Linux
and standalone Quest remain unverified. Deferred: controller buttons and
haptics, hand tracking, passthrough.
