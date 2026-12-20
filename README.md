# neuswc for sweetWL

A fork of [neuswc](https://git.sr.ht/~shrub900/neuswc), the C library
that [sweetWL](https://github.com/Levi1Queda/sweetwl) uses to build a
Wayland compositor. This repository contains the library. Window layout,
workspaces, key bindings and the libseat session backend live in sweetWL.

**Building sweetWL?** Follow its [build instructions](https://github.com/Levi1Queda/sweetwl#build).
Its Makefile selects a tested revision of this fork and links it statically.
You can keep both checkouts side by side. No system-wide installation is needed.

## Changes from upstream

The fork starts at [upstream commit 0a80f1f](https://git.sr.ht/~shrub900/neuswc/commit/0a80f1f8a1a0792c61eb74f42933ff09b95e7215).
It keeps subsurfaces in stacking order when a window is raised, updates
pointer focus when columns move under a stationary cursor and lets the
compositor decide how to handle client fullscreen requests. Layer-shell
popups follow their parent when it moves. The optional window handler
`constraints_changed` lets a tiling compositor apply XDG minimum sizes
on surface commit and limit them to the available output area.

The original `swc_initialize` entry point and `struct swc_manager` remain
available. To opt in, pass a separate `struct swc_extensions` to
`swc_initialize_with_extensions`. See [swc.h](libswc/swc.h) for the signatures.

| Callback | When it runs |
| --- | --- |
| `output_bound` | A client binds an output and receives its initial state. |
| `click` | A button is pressed on a window or one of its child surfaces. |
| `swipe` | libinput starts, updates or ends a swipe. |
| `restore_focus` | A layer surface with keyboard focus is destroyed. |
| `fullscreen` | A client asks to enter or leave fullscreen. |

## Build the library

On Linux, use a C11 compiler, Meson 1.8 or later, Ninja, `pkg-config`,
`wayland-scanner` and `wayland-protocols`. Install the development files
for Wayland server and client, Pixman, xkbcommon, libdrm, libinput,
libudev and [neuwld](https://git.sr.ht/~shrub900/neuwld). The latter
provides the `wld` pkg-config module.

```sh
meson setup build -Dvideo=drm -Dudev=enabled -Dxwayland=disabled -Dexample=true
meson compile -C build
```

This builds the library, launcher, utilities and example compositor.
For a framebuffer build, use a separate build directory and `-Dvideo=fb`.
See [meson.options](meson.options) for other backends and build switches.

## Credits and license

Based on [wayland.fyi’s neuswc](https://git.sr.ht/~shrub900/neuswc),
itself a fork of Michael Forney’s [swc](https://github.com/michaelforney/swc).
See the [original swc documentation](https://github.com/michaelforney/swc#readme) and the [MIT license](LICENSE).
Upstream copyright and protocol notices remain in their respective files.
