# Checks run by `nix flake check`. None of them needs a Wayland session; the
# VM test (vm.nix, needs KVM) is exposed separately as vmTests.
{
  pkgs,
  self,
}: let
  inherit (pkgs) lib;
  system = pkgs.stdenv.hostPlatform.system;
  package = self.packages.${system}.wl-shimeji;
  mascot = self.packages.${system}.test-mascot;

  nixos = self.inputs.nixpkgs.lib.nixosSystem {
    modules = [
      self.nixosModules.default
      {
        nixpkgs.hostPlatform = system;
        boot.loader.grub.enable = false;
        fileSystems."/" = {
          device = "nodev";
          fsType = "tmpfs";
        };
        system.stateVersion = lib.trivial.release;

        services.wl-shimeji = {
          enable = true;
          plugins = ["niri" "hyprland"];
          mascots = [
            mascot
            {
              src = ./pack;
              name = "shimeji-test-blob-only";
              only = ["Blob"];
            }
          ];
          summon = ["Blob"];
          workAreaOffset.y = 30;
          settings.layer = "overlay";
          extraSettings.ie_throw_policy = 2;
        };
      }
    ];
  };

  # home-manager isn't an input: evaluate the module against stand-ins for
  # the few home-manager options it sets.
  home = lib.evalModules {
    modules = [
      self.homeModules.default
      ({lib, ...}: let
        any = lib.mkOption {
          type = lib.types.attrsOf lib.types.anything;
          default = {};
        };
      in {
        options = {
          assertions = lib.mkOption {
            type = lib.types.listOf lib.types.unspecified;
            default = [];
          };
          home.packages = lib.mkOption {
            type = lib.types.listOf lib.types.package;
            default = [];
          };
          systemd.user.services = any;
          systemd.user.sockets = any;
        };
        config = {
          _module.args.pkgs = pkgs;
          services.wl-shimeji = {
            enable = true;
            mascots = [mascot];
            autostart = false;
            settings.windowThrowing = true;
          };
        };
      })
    ];
  };
  hm = home.config;

  units = nixos.config.systemd.user.units;
  unitFile = name: "${units.${name}.unit}/${name}";
in {
  inherit package mascot;

  # Only the selected plugins are built in.
  plugins = pkgs.runCommandLocal "check-plugins" {} ''
    for p in niri hyprland kwin; do
      test -f ${package}/lib/wl_shimeji/lib''${p}support.so
    done
    plugins=${nixos.config.services.wl-shimeji.package.override {plugins = ["niri"];}}/lib/wl_shimeji
    test -f $plugins/libnirisupport.so
    test ! -e $plugins/libhyprlandsupport.so
    touch $out
  '';

  mascot-conversion = pkgs.runCommandLocal "check-mascot-conversion" {nativeBuildInputs = [pkgs.jq];} ''
    m=${mascot}/Shimeji.Blob
    jq -e '.name == "Shimeji.Blob"' $m/manifest.json > /dev/null
    for f in actions behaviors scripts; do jq -e . $m/$f.json > /dev/null; done
    test -f $m/assets/blob1.qoi
    test -f $m/assets/blob2.qoi
    touch $out
  '';

  nixos-module = pkgs.runCommandLocal "check-nixos-module" {} ''
    set -x
    service=${unitFile "wl-shimeji.service"}
    grep -q "^ExecStart=.*/bin/shimeji-overlayd -c /nix/store/.*-shimeji-overlayd.conf" $service
    grep -q "^Nice=10" $service
    grep -q "^ListenSequentialPacket=%t/shimeji-overlayd.sock" ${unitFile "wl-shimeji.socket"}
    grep -q "^WantedBy=graphical-session.target" ${unitFile "wl-shimeji-summon.service"}

    conf=$(grep -o '/nix/store/[^ ]*-shimeji-overlayd.conf' $service)
    grep -qx overlay_layer=3 $conf
    grep -qx workarea_offset_y=30 $conf
    grep -qx workarea_offset_x=-1 $conf
    grep -qx ie_throw_policy=2 $conf
    grep -qx ie_interactions=true $conf

    summon=$(grep -o '^ExecStart=.*' ${unitFile "wl-shimeji-summon.service"} | cut -d= -f2)
    grep -q "Shimeji.Blob" $summon
    touch $out
  '';

  home-manager-module = let
    service = hm.systemd.user.services.wl-shimeji;
    ok =
      lib.hasInfix "/bin/shimeji-overlayd -c /nix/store/" service.Service.ExecStart
      && hm.systemd.user.sockets.wl-shimeji.Install.WantedBy == ["sockets.target"]
      && !(hm.systemd.user.services ? wl-shimeji-summon)
      && lib.all (a: a.assertion) hm.assertions;
  in
    assert lib.assertMsg ok "home-manager module produced unexpected units";
      pkgs.runCommandLocal "check-home-manager-module" {} ''
        # Through the shell: the unit string carries the conf file as a dependency.
        conf=$(echo "${service.Service.ExecStart}" | grep -o "/nix/store/[^ ]*-shimeji-overlayd.conf")
        grep -qx ie_throwing=true $conf
        touch $out
      '';

  sources = pkgs.runCommandLocal "check-sources-json" {nativeBuildInputs = [pkgs.jq];} ''
    jq -e '
      (.rev | test("^[0-9a-f]{40}$"))
      and (.hash | test("^sha256-[A-Za-z0-9+/]{43}=$"))
      and (.date | test("^[0-9]{4}-[0-9]{2}-[0-9]{2}$"))
      and (keys == ["date", "hash", "rev"])
    ' ${../sources.json} > /dev/null
    touch $out
  '';

  shell-scripts = pkgs.runCommandLocal "check-shell-scripts" {nativeBuildInputs = [pkgs.shellcheck];} ''
    shellcheck ${../scripts/update.sh}
    touch $out
  '';

  format = pkgs.runCommandLocal "check-format" {nativeBuildInputs = [pkgs.alejandra];} ''
    cp -r ${../.} src
    chmod -R u+w src
    alejandra --check src
    touch $out
  '';
}
