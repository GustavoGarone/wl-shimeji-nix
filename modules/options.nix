# Options shared by the NixOS and home-manager modules.
{
  lib,
  pkgs,
  defaultPackage,
}: let
  inherit (lib) mkOption mkEnableOption types;

  mascotSource = types.submodule {
    options = {
      src = mkOption {
        type = types.either types.package types.path;
        description = "Shimeji-ee pack: a zip file or a directory.";
      };
      name = mkOption {
        type = types.str;
        default = "shimeji-pack";
        description = "Name of the converted pack's store path.";
      };
      patches = mkOption {
        type = types.listOf types.path;
        default = [];
        description = "Patches applied to the pack's root (the directory holding conf/ and img/).";
      };
      postPatch = mkOption {
        type = types.lines;
        default = "";
        description = "Shell commands run in the pack's root after patching.";
      };
      only = mkOption {
        type = types.nullOr (types.listOf types.str);
        default = null;
        example = ["Mae"];
        description = "Mascots (directories under img/) to convert; null converts all.";
      };
      root = mkOption {
        type = types.nullOr types.str;
        default = null;
        description = "The pack's root inside src, if src holds several packs.";
      };
    };
  };

  bool = default: description:
    mkOption {
      type = types.bool;
      inherit default description;
    };
in {
  enable = mkEnableOption "wl_shimeji, desktop mascots for Wayland";

  package = mkOption {
    type = types.package;
    default = defaultPackage pkgs;
    defaultText = lib.literalMD "wl-shimeji from this flake";
    description = "The wl_shimeji package. Its plugins are set by `plugins`.";
  };

  plugins = mkOption {
    type = types.listOf (types.enum ["niri" "hyprland" "kwin"]);
    default = ["niri" "hyprland" "kwin"];
    description = ''
      Window-interaction plugins to build in. Each one stays idle unless its
      compositor is running, so the default works on all three.
    '';
  };

  mascots = mkOption {
    type = types.listOf (types.oneOf [types.package types.path mascotSource]);
    default = [];
    example = lib.literalExpression ''
      [
        ./packs/NITW.zip
        { src = ./packs/other.zip; only = [ "Gregg" ]; patches = [ ./fix.patch ]; }
      ]
    '';
    description = ''
      Mascots to install, converted at build time. Each entry is a Shimeji-ee
      pack (a zip or a directory), an attribute set with `src` and options
      for the conversion, or an already converted pack (from `lib.mkMascot`).
      They are linked into wl_shimeji's prototypes directory; mascots
      imported by hand with `shimejictl import` are kept.
    '';
  };

  summon = mkOption {
    type = types.either (types.enum ["all"]) (types.listOf types.str);
    default = "all";
    example = ["Mae" "Gregg"];
    description = ''
      Mascots to summon when the graphical session starts: "all" for every
      installed mascot, or a list of names (as in img/, e.g. "Mae").
    '';
  };

  autostart = bool true ''
    Summon `summon` when the graphical session starts. Without it, the overlay
    still starts on demand when `shimejictl` is used.
  '';

  workAreaOffset = {
    x = mkOption {
      type = types.nullOr types.ints.unsigned;
      default = null;
      description = ''
        Width of panels on the left of the screen, in logical pixels. Only
        needed where the compositor's plugin can't report it (niri, sway) and
        a panel sits on the left; null detects it (KDE, Hyprland) or assumes 0.
      '';
    };
    y = mkOption {
      type = types.nullOr types.ints.unsigned;
      default = null;
      description = ''
        Height of panels at the top of the screen, in logical pixels. Only
        needed where the compositor's plugin can't report it (niri, sway) and
        not all panels are at the top; null detects it (KDE, Hyprland) or
        assumes all reserved space is at the top.
      '';
    };
  };

  settings = {
    breeding = bool true "Let mascots multiply.";
    dragging = bool true "Let mascots be picked up and dragged with the pointer.";
    windowInteractions = bool true "Let mascots walk on, climb and hang from windows (needs a plugin for the compositor).";
    windowThrowing = bool false "Let mascots carry and throw windows. Moves your windows; floating ones only on niri and Hyprland.";
    cursorPosition = bool true "Let mascots follow the pointer (where the compositor's plugin provides it).";
    mascotLimit = mkOption {
      type = types.ints.positive;
      default = 20;
      description = "Maximum number of mascots at once, breeding included.";
    };
    layer = mkOption {
      type = types.enum ["background" "bottom" "top" "overlay"];
      default = "top";
      description = ''
        Layer-shell layer of the overlay. "top" keeps mascots under fullscreen
        windows; "overlay" puts them above everything.
      '';
    };
    interpolationFramerate = mkOption {
      type = types.ints.unsigned;
      default = 0;
      description = "Frame rate to interpolate mascot movement at; 0 keeps the native 25 fps (cheapest).";
    };
    dismissAnimations = bool true "Play an animation when a mascot is dismissed.";
    perMascotInteractions = bool true "Let mascots interact with each other.";
    tablets = bool true "Accept drawing-tablet input.";
    unifiedOutputs = bool false "Treat all monitors as one surface.";
    multiheadThrowing = bool false "Let thrown mascots fly to other monitors.";
    multiheadDragging = bool false "Let dragged mascots move to other monitors.";
    scale = mkOption {
      type = types.numbers.positive;
      default = 1.0;
      description = "Mascot size multiplier.";
    };
    opacity = mkOption {
      type = types.numbers.between 0 1;
      default = 1.0;
      description = "Mascot opacity.";
    };
  };

  extraSettings = mkOption {
    type = types.attrsOf (types.oneOf [types.bool types.int types.float types.str]);
    default = {};
    example = {pointer_middle_value = 2;};
    description = "Other keys for shimeji-overlayd.conf, written as given.";
  };
}
