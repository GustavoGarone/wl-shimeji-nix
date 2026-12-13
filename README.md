# wl-shimeji-nix

A Nix flake that packages [wl_shimeji](https://github.com/CluelessCatBurger/wl_shimeji),
a native Wayland reimplementation of Shimeji-ee desktop mascots. It adds:

- patches that fix window coordinates when panels are present, along with a few crashes and bugs;
- plugins so mascots can stand on, climb and throw windows on niri, Hyprland and KDE (KWin 6);
- a builder that converts Shimeji-ee packs at build time;
- NixOS and home-manager modules.

Shimeji packs are not included. You bring your own.

## Use

```nix
inputs.wl-shimeji-nix = {
  url = "github:GustavoGarone/wl-shimeji-nix";
  inputs.nixpkgs.follows = "nixpkgs";
};
```

home-manager:

```nix
imports = [inputs.wl-shimeji-nix.homeModules.default];

services.wl-shimeji = {
  enable = true;
  mascots = [
    # A Shimeji-ee pack: a zip, a directory, or a fetcher result. The
    # directory holding conf/ and img/ is found wherever it is nested.
    ./packs/my-pack.zip
    {
      src = ./packs/other;
      only = ["Mae"];  # convert only some of the pack's mascots
    }
  ];
  summon = ["Mae"];  # or "all" (default)
  settings = {
    mascotLimit = 10;
    windowThrowing = true;  # off by default: it moves your windows
  };
};
```

NixOS: `nixosModules.default` takes the same `services.wl-shimeji` options and
defines `systemd.user` units for every user.

Other outputs:

- `packages.<system>.wl-shimeji`, also `default`;
- `overlays.default`, which provides `wl-shimeji` and `mkShimejiMascot`;
- `lib.mkMascot pkgs { src; name; patches; only; }`, which takes a nixpkgs instance first;
- `nix run .#shimejictl`.

### Options

| option | default | |
|---|---|---|
| `plugins` | `["niri" "hyprland" "kwin"]` | Each plugin checks at startup whether its compositor is running and stays inactive otherwise, so it's fine to keep all of them. |
| `mascots` | `[]` | Packs to convert, as paths, packages or `{ src, name, patches, postPatch, only, root }`. |
| `summon` | `"all"` | What gets summoned at login. |
| `autostart` | `true` | Without it, the overlay only starts on demand (socket activation). |
| `workAreaOffset.{x,y}` | `null` | Panel size, for compositors whose plugin can't report it. See below. |
| `settings.*` | | Typed: `breeding`, `dragging`, `windowInteractions`, `windowThrowing`, `cursorPosition`, `mascotLimit`, `layer`, `interpolationFramerate`, `dismissAnimations`, `perMascotInteractions`, `tablets`, `unifiedOutputs`, `multiheadThrowing`, `multiheadDragging`, `scale`, `opacity`. |
| `extraSettings` | `{}` | Raw `key = value` pairs for `shimeji-overlayd.conf`. |

The config file is generated, so `shimejictl config set` changes are lost when
the overlay restarts. Set things through the module instead.

### Units

- `wl-shimeji.socket` and `wl-shimeji.service`: the overlay. It starts when a
  client connects and exits when no mascots and no clients are left. Before
  starting, the service links the declared packs into
  `~/.local/share/wl_shimeji/shimejis`. It only replaces links that point into
  the Nix store, so packs you imported by hand are kept.
- `wl-shimeji-summon.service`: summons `summon` when `graphical-session.target` starts.

The units need `WAYLAND_DISPLAY` in the systemd user environment. niri-session
and Plasma set it up. On Hyprland, use uwsm or run
`dbus-update-activation-environment --systemd WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE`.
The niri and Hyprland plugins find the compositor's socket from
`WAYLAND_DISPLAY` when `NIRI_SOCKET` or `HYPRLAND_INSTANCE_SIGNATURE` is missing.

## Compositors

| | window interactions | throwing | panel offset |
|---|---|---|---|
| niri | floating windows | floating windows | assumed at the top; set `workAreaOffset` otherwise |
| Hyprland (tested on 0.57, `.conf` or Lua config) | focused window, tiled or floating | floating windows | from `monitors[].reserved` |
| KDE Plasma 6 (KWin 6.x) | active window | yes | from KWin's work area |
| sway / other wlroots | none (no plugin) | | assumed at the top |

Mascots only interact with the active or most recently focused window, which
is a limitation of wl_shimeji's plugin API. With `layer = "top"` (the default),
mascots stay below fullscreen windows.

How each compositor was tested:

- niri: live session.
- Hyprland 0.57: nested session. Throwing and `shimejictl restore-windows`
  were tested.
- KWin 6.8: headless `kwin_wayland --virtual`, with a panel at the top and at the bottom.

## Patches

`patches/wl_shimeji/`, applied in order. Each patch is written so it could be sent upstream.

1. Window and cursor positions are mapped to the overlay surface. The layer
   surface respects panels' exclusive zones, so it doesn't start at the
   output origin. Upstream assumed it did, which put every window off by the
   bar height. The offset comes from a plugin (new optional export
   `wl_shimeji_plugin_workarea`), from config (`workarea_offset_x/y`), or is
   inferred from the surface size.
2. Plugin crash recovery: locals that live across `setjmp`/`longjmp` are made
   `volatile`, and plugins unloaded after a crash are skipped.
3. shimejictl:
   - `convert` works offline, which allows build-time conversion;
   - `-x`/`-y` no longer crash;
   - `set-behavior -i` finds mascots;
   - `summon -b` is honoured;
   - palette PNGs convert.
4. io: symlinked prototypes are found, which is needed because the store-linked packs are symlinks.
5. The root surface uses a 1×1 buffer scaled with `wp_viewporter` instead of
   a full-output transparent buffer, so the compositor doesn't import an
   output-sized buffer (8 MB at 1080p). That saving is on the compositor side
   and isn't measured here.

`patches/kwinsupport/`: the KWin script failed completely on KWin 6.8
(`visibleGeometryChanged` was removed). The patch fixes that, reports work
areas, and fixes a D-Bus error check.

The package is also built with `-O2 -flto`. Upstream's Makefile sets no
optimisation level, so a plain Nix build is `-O0`. In practice the flags make
no measurable difference (see below).

## Measurements

Overlay process only, with a two-character pack, on niri, a 1080p output and
a Ryzen 3 2200G. Each figure is averaged over 60 s, measured after a 10 s
warm-up, from `/proc/<pid>/stat`, with peak VmRSS.

| build | mascots | CPU (% of one core) | RSS |
|---|---|---|---|
| upstream, `-O0` | 2 | 0.23 | 11.4 MiB |
| this flake, no plugins | 2 | 0.13 | 11.4 MiB |
| upstream, `-O0` | 10 | 0.25 | 11.5 MiB |
| this flake, no plugins | 10 | 0.25 | 11.5 MiB |
| this flake, niri plugin | 10 | 0.43 | 12.0 MiB |

wl_shimeji is already cheap, and compiler flags don't change that. The
differences between the first four rows are noise. The niri plugin adds
about 0.2% CPU for following the event stream and handling window
collisions. For comparison, ShimeLinux (Java) used about 250 MB for the same
pack.

## Updates

`sources.json` pins wl_shimeji's `main`, with its submodules. `scripts/update.sh`
bumps it (`--check` reports only, `--dry-run` doesn't write). The `Update`
workflow runs it daily and `nix flake update` on Mondays. It verifies the
result with `nix flake check` and a build, then pushes to `main`. If an
upstream change breaks a patch, it opens an "Auto-update failed" issue instead.

CI also boots a NixOS VM (`vmTests.x86_64-linux.default`) running headless
sway. The VM starts the units, summons a test mascot and checks that it
appears in a screenshot.

## License

GPL-2.0, same as wl_shimeji.
