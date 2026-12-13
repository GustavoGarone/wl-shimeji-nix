# What the NixOS and home-manager modules generate from the shared options:
# the config file, the helper scripts and the systemd user units (in a
# neutral form each module maps to its own syntax).
{
  lib,
  pkgs,
  cfg,
  mkMascot,
}: let
  package =
    if cfg.package ? override
    then cfg.package.override {inherit (cfg) plugins;}
    else cfg.package;

  packs =
    map (
      m:
        if lib.isDerivation m
        then m
        else if builtins.isAttrs m
        then mkMascot m
        else
          mkMascot {
            src = m;
            name = lib.strings.sanitizeDerivationName "shimeji-${baseNameOf (toString m)}";
          }
    )
    cfg.mascots;

  s = cfg.settings;
  layers = {
    background = 0;
    bottom = 1;
    top = 2;
    overlay = 3;
  };
  orAuto = v:
    if v == null
    then -1
    else v;

  values =
    {
      breeding = s.breeding;
      dragging = s.dragging;
      ie_interactions = s.windowInteractions;
      ie_throwing = s.windowThrowing;
      cursor_data = s.cursorPosition;
      mascot_limit = s.mascotLimit;
      overlay_layer = layers.${s.layer};
      interpolation_framerate = s.interpolationFramerate;
      allow_dismiss_animations = s.dismissAnimations;
      per_mascot_interactions = s.perMascotInteractions;
      tablets_enabled = s.tablets;
      unified_outputs = s.unifiedOutputs;
      allow_throwing_multihead = s.multiheadThrowing;
      allow_dragging_multihead = s.multiheadDragging;
      mascot_scale = s.scale;
      mascot_opacity = s.opacity;
      workarea_offset_x = orAuto cfg.workAreaOffset.x;
      workarea_offset_y = orAuto cfg.workAreaOffset.y;
    }
    // cfg.extraSettings;

  render = v:
    if builtins.isBool v
    then lib.boolToString v
    else toString v;

  configFile =
    pkgs.writeText "shimeji-overlayd.conf"
    (lib.concatStrings (lib.mapAttrsToList (k: v: "${k}=${render v}\n") values));

  # Link the declared mascots into wl_shimeji's prototypes directory. Links
  # into the Nix store that are no longer declared go away; mascots imported
  # by hand (real directories) are left alone.
  prepare = pkgs.writeShellScript "wl-shimeji-prepare" ''
    set -eu
    dir="''${XDG_DATA_HOME:-$HOME/.local/share}/wl_shimeji/shimejis"
    mkdir -p "$dir"
    for link in "$dir"/*; do
      if [ -L "$link" ]; then
        case "$(readlink "$link")" in
          /nix/store/*) rm -f "$link" ;;
        esac
      fi
    done
    for pack in ${lib.escapeShellArgs packs}; do
      for mascot in "$pack"/*/; do
        mascot=''${mascot%/}
        name=$(basename "$mascot")
        if [ -e "$dir/$name" ] && [ ! -L "$dir/$name" ]; then
          echo "wl-shimeji: $dir/$name exists and isn't managed by Nix, keeping it" >&2
          continue
        fi
        ln -sfn "$mascot" "$dir/$name"
      done
    done
  '';

  summon = pkgs.writeShellScript "wl-shimeji-summon" ''
    set -u
    dir="''${XDG_DATA_HOME:-$HOME/.local/share}/wl_shimeji/shimejis"
    ${
      if cfg.summon == "all"
      then ''
        names=()
        for mascot in "$dir"/Shimeji.*; do
          [ -e "$mascot" ] && names+=("$(basename "$mascot")")
        done
      ''
      else ''
        names=(${lib.escapeShellArgs (map (n:
          if lib.hasPrefix "Shimeji." n
          then n
          else "Shimeji.${n}")
        cfg.summon)})
      ''
    }
    status=0
    for name in "''${names[@]}"; do
      ${package}/bin/shimejictl summon "$name" || status=1
    done
    exit $status
  '';
in {
  inherit package packs configFile;

  # Neutral unit descriptions; see nixos.nix and home-manager.nix.
  socket = {
    description = "wl_shimeji overlay socket";
    listen = "%t/shimeji-overlayd.sock";
  };

  service = {
    description = "wl_shimeji desktop mascots overlay";
    after = ["graphical-session.target"];
    partOf = ["graphical-session.target"];
    serviceConfig = {
      Type = "simple";
      ExecStartPre = "${prepare}";
      ExecStart = "${package}/bin/shimeji-overlayd -c ${configFile}";
      Restart = "on-failure";
      RestartSec = 5;
      Nice = 10;
    };
  };

  summonService = {
    description = "Summon wl_shimeji mascots";
    # Mascots are linked by the overlay's ExecStartPre, so it starts first.
    wants = ["wl-shimeji.service"];
    after = ["graphical-session.target" "wl-shimeji.service"];
    partOf = ["graphical-session.target"];
    wantedBy = ["graphical-session.target"];
    serviceConfig = {
      Type = "oneshot";
      ExecStart = "${summon}";
    };
  };
}
