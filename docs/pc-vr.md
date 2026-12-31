# Experimental PC VR

This branch uses a Windows OpenXR runtime with desktop OpenGL (WGL), a stereo headset and two tracked controllers.
The window still shows the normal editor. In the headset the scene is stereoscopic and the main window's ImGui
controls appear on a transparent panel above your left grip. The panel stays upright and faces you.

## Build and launch

Use the [normal build prerequisites](building.md) and Visual Studio 2022 with Desktop development with C++.
The commands below assume a bootstrapped vcpkg checkout with VCPKG_ROOT set in PowerShell.
The [OpenXR loader](https://vcpkg.io/en/package/openxr-loader.html) provides the headers and CMake package.

```powershell
git clone --branch feat/pc-openxr https://github.com/IxxyXR/SculptForge.git
cd SculptForge
& "$env:VCPKG_ROOT\vcpkg.exe" install openxr-loader:x64-windows
cmake -S . -B build-vr -G "Visual Studio 17 2022" -A x64 -DSCULPTFORGE_OPENXR=ON "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build-vr --config Release --target sculptforge --parallel 4
$env:SF_OPENXR = "1"
.\build-vr\Release\sculptforge.exe
```

Connect the headset and set its PC runtime as the active OpenXR runtime before launching. Look forward at startup
to place the scene. Keep the desktop window open and unminimized. Use a single perspective view for the first test.
Remove the launch flag with `Remove-Item Env:SF_OPENXR` to run the same binary in desktop mode.
The default CMake build leaves out OpenXR entirely. A VR build needs the loader DLL even in desktop mode.

If VR initialization fails, the editor continues on the desktop. Look for `OpenXR unavailable` in SDL logging.
Check that the runtime supports `XR_KHR_opengl_enable` and that the headset and editor use the same GPU.
For console diagnostics, build and run RelWithDebInfo in place of Release.

## Two-handed canvas navigation

Hold both grip buttons to grab the canvas. Move your hands together to translate it,
spread them apart to enlarge it, or bring them closer to shrink it. Turn the line
between your hands or twist both wrists to rotate around the midpoint. Release either
grip to leave the canvas in place. The panel and laser disappear during navigation.
Release the trigger before starting a new stroke.

Navigation changes only the VR view. Sculpting still uses the desktop camera for
the final pick, so surfaces hidden from that camera may require a desktop orbit.

## Headset smoke test

1. Open a small sphere. Lean sideways and check that the model stays in place with correct depth in each eye.
2. Raise your left hand. Check that the shelves and trays follow it and the middle shows the live scene through the panel.
3. Aim the right ray at a menu, squeeze and release the trigger, then drag a brush slider. The cyan pointer should turn amber while pressed.
4. Point through the empty centre or move the panel aside. Draw a short stroke on the front of the sphere and check its position on the monitor. Undo it.
5. Open the runtime dashboard during a drag. Release the trigger and return. Check that the drag ended and a fresh press works.
6. Hold both grips and combine translation, rotation and scale. Release one grip
   and check the canvas stays still. Grab again at a different hand spacing and check
   for jumps. Verify that the laser still ends on the mesh after scaling.
7. Resize the desktop window, check panel alignment again, then exit VR and verify normal desktop input.

## Scope

The trigger maps to left click and drag. The laser uses the active part's surface and maps the result back to the
desktop canvas. The desktop camera still determines which surfaces a brush can edit. Rotate the desktop view to
work on the back. There is no pressure, second mouse button, scroll wheel or two-hand manipulation yet.
Desktop overlays can appear on the panel. Detached windows and native file dialogs remain on the monitor.
The renderer draws the desktop and both eyes each frame, so start with a low triangle count.
