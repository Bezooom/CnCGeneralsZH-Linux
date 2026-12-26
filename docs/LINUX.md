# Linux port

This fork builds and runs Command & Conquer: Generals Zero Hour on Linux. The retail game content
is the 2003 release, unchanged; what this fork adds is the layer underneath it: the engine's
Direct3D 8 calls are decoded into one canonical vertex format and replayed through Vulkan, and PAL
supplies the files, timing, registry, input and window the engine expects from Windows. The fork
also tracks a few generated or community replacements under `GeneralsMD/Code/Data/` (Russian
strings and voice-over, generated soundtrack tracks, and the loading-screen texture).

The work is tracked in [`PORT_TO_LINUX_PLAN.md`](../PORT_TO_LINUX_PLAN.md). Current fork
progress, remake credits and verification notes are in [`PROGRESS.md`](PROGRESS.md).

## Requirements

- GCC 13 and a C++17 toolchain
- CMake 3.20+ and Ninja
- Vulkan loader and headers, with a working Vulkan 1.1 device
- OpenAL, libav (for audio and video)
- Wayland client libraries (`wayland-client`, `wayland-cursor`, `xkbcommon`) and Xlib (`libx11`)
- SDL2/SDL3 are not used for the window; PAL talks to Wayland (`wayland-client`, `wayland-cursor`,
  `xkbcommon`) and X11 (`libx11`) directly. CMake still contains a legacy SDL2 probe, but it is not
  required by the native Linux window path.

## Build and test

```console
cmake -S GeneralsMD/Code -B GeneralsMD/build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build GeneralsMD/build-linux
ctest --test-dir GeneralsMD/build-linux --output-on-failure
```

The build copies `generals` into `GeneralsMD/Run/`. You still need your own Zero Hour install for
the data files, exactly as the Windows build does: put the game's `*.big` archives and the base
game's `*.big` files where the Windows instructions say.

## Running

The window has a native Wayland path (`xdg-shell` plus a Wayland Vulkan surface) and an X11 path.
The default is Wayland when `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` are both set; otherwise X11 is
used. Set `GENERALS_WINDOW=wayland` or `GENERALS_WINDOW=x11` before launch to override.

Under a Wayland session, the old XWayland path measured about 40-60 ms in `vkQueuePresentKHR`
against 0.05 ms in X11. The native Wayland path added later reached 39-46+ FPS in the test window
after the forced FPS limiter was removed; measurements are specific to that scene and machine.

## What the port contains

| Area | Where |
| :--- | :--- |
| PAL: files, timing, registry, input, window | `GeneralsMD/Code/Platform/PAL_*.cpp` |
| Direct3D 8 to Vulkan shim | `GeneralsMD/Code/Libraries/Source/WWVegas/WW3D2/ww3d_d3d9.h`, `GeneralsMD/Code/Platform/PAL_Vulkan.cpp` |
| Native Wayland window, Vulkan surface and Wayland/X11 input | `GeneralsMD/Code/Platform/PAL_Window.cpp`, `PAL_Vulkan.cpp` |
| Remake effects and model states | `W3DRemakeFx.cpp`, `W3DModelDraw.cpp` |
| Generated loading-screen texture | `Code/Data/Art/Textures/Mp_Loaduserinterface_00b.tga` |
| Tests, including the Vulkan smoke and PAL suites | `GeneralsMD/Code/Tests` |

The Vulkan surface owns its own Xlib connection, closed before the window's. Sharing the window's
`Display` crashed in `XCloseDisplay` at shutdown; the separate connection is the empirically
working arrangement, not a proved root cause.

## Known limits

- Full HUD/command-bar redesign and custom font replacement are not done yet; the current UI uses
  Liberation Sans for Cyrillic.
- The Vulkan renderer keeps a single pipeline per blend mode and one canonical vertex layout, so
  the shim is the cost centre on slow paths; the terrain now culls its tiles and the interface
  batches by texture page.

## Licensing

The source is GPL v3, inherited from the code EA released. The repository history was scrubbed of
the game's asset blobs: no `.big` archive, map, model, texture or other EA asset belongs here.
Small generated UI/text replacements authored for this fork are tracked under `GeneralsMD/Code/Data/`
(`Art/Textures/Mp_Loaduserinterface_00b.tga`, `Audio/`, `Russian/`, `Window/`). Remake graphics from
[asafb2k/zero-hour-remake](https://github.com/asafb2k/zero-hour-remake) are loaded from the user's
own `remake-v0.1.0` mod archive, not redistributed in this repository.

The WW3D engine expects four `RequiredAssets` files at runtime (`w3d_missing_texture.tga` and the
projector and shatter samples). They are not in this repository; take them from the WW3D source drop
alongside your game data if a path needs them.
