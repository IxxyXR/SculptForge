# Experimental PC VR

This branch uses a Windows OpenXR runtime with desktop OpenGL (WGL), a stereo headset and two tracked controllers.
The headset shows the stereo scene and a two-sided control panel attached to the left grip.
The desktop window mirrors the left eye during stereo rendering.

## Launch

Download `SculptForge-PC-VR-x64.zip` from the [PC VR preview release](https://github.com/IxxyXR/SculptForge/releases/tag/pc-vr-preview)
and extract the entire ZIP. Each successful [branch build](https://github.com/IxxyXR/SculptForge/actions/workflows/pc-vr.yml)
updates this unsigned Windows x64 preview.

Double-click `sculptforge.exe` in the extracted folder (or `build-vr\Release\sculptforge.exe` for a local build). VR-enabled builds try OpenXR
automatically. Connect the headset and select its PC runtime before launching.
Look forward at startup to place the scene. Keep the desktop window open and
unminimized.

If the runtime reports no headset or OpenXR initialization fails, the editor
continues in desktop mode. To skip OpenXR entirely, launch with `--desktop`
or append that flag to a Windows shortcut's Target field.

```powershell
.\build-vr\Release\sculptforge.exe --desktop
```

## Build

Use the [normal build prerequisites](building.md) and Visual Studio 2022 with Desktop development with C++.
The commands below assume a bootstrapped vcpkg checkout with VCPKG_ROOT set in PowerShell.
The [OpenXR loader](https://vcpkg.io/en/package/openxr-loader.html) provides the headers and CMake package.

```powershell
git clone --branch feat/pc-openxr https://github.com/IxxyXR/SculptForge.git
cd SculptForge
& "$env:VCPKG_ROOT\vcpkg.exe" install openxr-loader:x64-windows
cmake -S . -B build-vr -G "Visual Studio 17 2022" -A x64 -DSCULPTFORGE_OPENXR=ON "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build-vr --config Release --target sculptforge --parallel 4
```

The default CMake build leaves out OpenXR entirely. A VR build needs the loader DLL even in desktop mode.

If VR initialization fails, look for `OpenXR unavailable` in SDL logging.
Check that the runtime supports `XR_KHR_opengl_enable` and that the headset and editor use the same GPU.
For console diagnostics, build and run RelWithDebInfo in place of Release.

## Controller panel

The left grip carries a 38 cm wide panel. Its top edge tilts 90 degrees away
from you in grip space. Only the front has controls. The solid charcoal back
blocks the laser so you cannot start a stroke through it. The
panel uses its own compact layout, with the trays beside the tools and the
stroke controls below. Move it out of the way to aim at the model.

On the left controller, press X (A on Index) to undo or Y (B on Index) to redo.
Holding either button does not repeat. If you press it during a stroke,
release the right trigger before drawing again.

On the right controller, hold A to smooth or B to invert the brush direction.
Release the button to return to the selected brush or direction. Changing Smooth
during a stroke starts a new undo step. Invert works within the same stroke.

## Thumbsticks

| Stick | Up / down | Right / left | Click |
| --- | --- | --- | --- |
| Right | Grow / shrink brush | Raise / lower intensity | Toggle the brush picker on the left panel |
| Left | Increase / decrease falloff | Next / previous built-in brush | Reset canvas position, rotation and scale in front of you |

Push a little for fine adjustments or farther for faster changes. Return to
centre before switching axes. Flick to change brushes once, or hold to repeat.
Brush cycling pauses during a stroke. Hold right A to adjust Smooth intensity.

## Two-handed canvas navigation

Hold both grip buttons to grab the canvas. Move your hands together to translate it,
spread them apart to enlarge it, or bring them closer to shrink it. Turn the line
between your hands or twist both wrists to rotate around the midpoint. Release either
grip to leave the canvas in place. The panel and laser disappear during navigation.
Release the trigger before starting a new stroke.

Navigation changes only the VR view. Aim the laser at the active part to sculpt
from any side. The controller supplies the brush ray, including for queued dabs.
The brush and its preview scale with the model. Enlarging the canvas also
enlarges the ring in the headset, keeping its coverage of the surface unchanged.

## Headset smoke test

1. Open a small sphere. Lean sideways and check that the model stays in place with correct depth in each eye.
2. Raise your left hand. Roll and tilt the grip. Check that the panel stays fixed to it
   and labels appear only on the front. Check that the trays fill the former viewport.
3. Aim the right ray at a menu, squeeze and release the trigger, then drag a brush slider. The cyan pointer should turn amber while pressed.
4. Flip the panel over and check that pressing the trigger on the plain back neither
   changes the slider nor sculpts through the panel. Move the panel aside,
   draw a short stroke on the front of the sphere and check its position on the monitor. Undo it.
5. Open the runtime dashboard during a drag. Release the trigger and return. Check that the drag ended and a fresh press works.
6. Hold both grips and combine translation, rotation and scale. Release one grip
   and check the canvas stays still. Grab again at a different hand spacing and check
   for jumps. Verify that the laser still ends on the mesh after scaling.
7. Rotate the sphere halfway around using the grips. Sculpt on the newly exposed side,
   rotate back, and verify the original front is untouched (disable symmetry first).
8. Resize the desktop window, check panel alignment again, then exit VR and verify normal desktop input.

## Scope

The trigger clicks and drags on the panel. On the model it drives the active tool
using the right controller's viewpoint. There is no pressure, second mouse button or scroll wheel yet.
Desktop overlays can appear on the panel. Detached windows and native file dialogs remain on the monitor.
During stereo rendering the monitor mirrors a centre crop of the left eye. The
controller panel is a separate OpenXR layer and does not appear in the mirror.
