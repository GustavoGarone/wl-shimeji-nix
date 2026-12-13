# home-manager module.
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
    assertions = [
      {
        assertion = pkgs.stdenv.hostPlatform.isLinux;
        message = "services.wl-shimeji: wl_shimeji only runs on Linux.";
      }
    ];

    home.packages = [c.package];

    systemd.user.sockets.wl-shimeji = {
      Unit.Description = c.socket.description;
      Socket.ListenSequentialPacket = c.socket.listen;
      Install.WantedBy = ["sockets.target"];
    };

    systemd.user.services.wl-shimeji = {
      Unit = {
        Description = c.service.description;
        After = c.service.after;
        PartOf = c.service.partOf;
      };
      Service = c.service.serviceConfig;
    };

    systemd.user.services.wl-shimeji-summon = lib.mkIf cfg.autostart {
      Unit = {
        Description = c.summonService.description;
        Wants = c.summonService.wants;
        After = c.summonService.after;
        PartOf = c.summonService.partOf;
      };
      Service = c.summonService.serviceConfig;
      Install.WantedBy = c.summonService.wantedBy;
    };
  };
}
