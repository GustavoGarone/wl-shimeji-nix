# NixOS module: systemd user units for every user's graphical session.
{
  packageFor,
  mkMascotFor,
}: {
  config,
  lib,
  pkgs,
  ...
}: let
  cfg = config.services.wl-shimeji;
  c = import ./common.nix {
    inherit lib pkgs cfg;
    mkMascot = mkMascotFor pkgs;
  };
in {
  options.services.wl-shimeji = import ./options.nix {
    inherit lib pkgs;
    defaultPackage = packageFor;
  };

  config = lib.mkIf cfg.enable {
    environment.systemPackages = [c.package];

    systemd.user.sockets.wl-shimeji = {
      inherit (c.socket) description;
      wantedBy = ["sockets.target"];
      socketConfig.ListenSequentialPacket = c.socket.listen;
    };

    systemd.user.services.wl-shimeji = {
      inherit (c.service) description after partOf serviceConfig;
    };

    systemd.user.services.wl-shimeji-summon = lib.mkIf cfg.autostart {
      inherit (c.summonService) description wants after partOf wantedBy serviceConfig;
    };
  };
}
