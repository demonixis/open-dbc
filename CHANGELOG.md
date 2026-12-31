# Changelog

## 0.5.0 - 2026-12-31

First public release.

- Runs DarkBASIC Classic and DarkBASIC Professional programs through a typed
  frontend, verified bytecode and a cooperative VM, rendered with SDL3 GPU
  (Vulkan, Metal).
- One `opendbc` executable: the Studio (code editor, Scene view with snapping, a
  paint tool and the transforms of any program, snippets, project creation,
  Build window) and the command line. The Studio speaks English and French and
  has dark and light themes.
- New projects default to DBPro, and the Scene view edits DBPro projects only;
  levels written for Classic are BASIC and keep running.
- Exports to macOS (Apple silicon), Windows, Linux, Android and iOS with
  `opendbc-runner`. Desktop release archives bundle the desktop `opendbc-runner`
  only; iOS and Android export hosts are built separately from source.
- Windows releases support both native MSVC (`windows-release` preset, with
  vendored DXC for `Build → Compile HLSL Effect…`) and `llvm-mingw`
  cross-compilation (`windows-cross` / `windows-cross-arm64`, without DXC).
- Multiplayer over ENet in Classic and DBPro, native plugins through `LOAD DLL`, DBPro BSP
  worlds, animations in Classic and DBPro, and DBPro desktop VR through OpenXR.
- Physics on Jolt through the DBPro ODE forms, stepped at a fixed rate: boxes, spheres,
  capsules, cylinders, triangle meshes and static compounds, forces and surfaces,
  collision messages, rays, ball and hinge joints and a character controller.
- Six demos and tutorials covering the 747 Classic help symbols, with CC0 assets.
- Classic accepts the undocumented forms its shipped programs use, listed in
  [architecture.md](docs/architecture.md#classic-forms-beyond-the-help).
- `LOAD MUSIC` renders MIDI files through a built-in General MIDI bank, the same on every
  platform and in exported games.
- DBPro's `SET BUMP MAPPING ON`, `SET CUBE MAPPING ON` and `SET OBJECT SPECULAR` draw
  through a Blinn-Phong path, with Fresnel reflections and mipmapped cubes; the stage
  forms of `TEXTURE OBJECT` work.
- DBPro cameras draw to images and clip at a plane; objects can be excluded, masked
  per camera, and given their own field of view and depth bias. `TEXTURE SCREEN` and
  `SET SCREEN EFFECT` show camera zero's image through a full-screen effect.
- DBPro automatic collision for objects and cameras, force feedback, fire and snow
  particles, and global shadow colour, shades and light.
- The DBPro profile catalogues every core form of the free DBPro release and those of
  DarkPHYSICS, the Enhancement Pack and 3D Cloth & Particles; those that do not run yet
  stop with `DBC2043`.
- The DBPro Enhancement Pack runs on every platform: file blocks as ZIP archives, data
  files, file maps, Ogg Vorbis playback and encoding, system information, speech, file
  dialogs, and EAX as stubs ([enhancement-pack.md](docs/enhancement-pack.md)). The forms of Dark Dynamix, DarkLIGHTS and Advanced Terrain stop
  with `DBC2049`, which names the plugin.
- DBPro's `SET GLOBAL OBJECT CREATION` draw orders, level of detail models, memblocks kept
  with objects and in DBO files, `REDUCE MESH`, `CONVERT OBJECT FVF` and `MAKE EMITTER`.
- DarkBASIC Classic CD1/CD2 compatibility fixes: short-palette 4/8-bit BMP expansion and
  RGBA32 model texture conversion, DirectX text `.X` material-list repair, inert AVI header
  dimensions, MIDI-first `LOAD MUSIC`, case-insensitive `#INCLUDE`/`OPEN TO READ`/`FILE EXIST`,
  and Windows-1252 text transcoding.
- DBPro parity improvements: local scoping for bare `x AS Type` inside `FUNCTION`, inline
  multi-word `TYPE` fields (`DOUBLE INTEGER`, `DOUBLE FLOAT`), corrected `CLONE OBJECT`,
  `CREATE BITMAP` and `CALL DLL` arities, and 35 unlocked non-3D commands (`FASTSYNC`,
  clipboard/registry, backbuffer queries, `RECORD SOUND`/`SAVE SOUND`, directory/drive
  queries, `EXECUTE FILE`, `GET MEMBLOCK PTR`, and `LOAD DLL`/`CALL DLL`/system memory).
- Dual-target macOS builds: full unsandboxed desktop target (`net.demonixis.opendbc.desktop`)
  and sandboxed Mac App Store / TestFlight target (`macos-mas` preset, `net.demonixis.opendbc`,
  Metal-only, App Sandbox entitlements, `PrivacyInfo.xcprivacy`, security-scoped bookmarks,
  native macOS app menu, and sandbox guards).
