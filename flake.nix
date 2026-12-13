{
  description = "wl_shimeji desktop mascots for Wayland, patched and optimised, with window interaction on niri, Hyprland and KDE";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = {
    self,
    nixpkgs,
  }: let
    inherit (nixpkgs) lib;
    systems = ["x86_64-linux" "aarch64-linux"];
    forAllSystems = f: lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});

    # Modules build against the host's own nixpkgs.
    packageFor = pkgs: pkgs.callPackage ./package.nix {};
    mkMascotFor = pkgs: pkgs.callPackage ./lib/mascot.nix {wl-shimeji = packageFor pkgs;};
    moduleArgs = {inherit packageFor mkMascotFor;};
  in {
    overlays.default = final: _: {
      wl-shimeji = final.callPackage ./package.nix {};
      mkShimejiMascot = final.callPackage ./lib/mascot.nix {};
    };

    nixosModules.default = import ./modules/nixos.nix moduleArgs;
    nixosModules.wl-shimeji = self.nixosModules.default;

    homeModules.default = import ./modules/home-manager.nix moduleArgs;
    homeModules.wl-shimeji = self.homeModules.default;
    homeManagerModules = self.homeModules;

    # Convert a Shimeji-ee pack at build time:
    #   wl-shimeji-nix.lib.mkMascot pkgs { src = ./pack.zip; }
    lib.mkMascot = mkMascotFor;

    packages = forAllSystems (pkgs: let
      wl-shimeji = packageFor pkgs;
    in {
      inherit wl-shimeji;
      default = wl-shimeji;
      # A tiny pack made for the tests, converted the way users' packs are.
      test-mascot = mkMascotFor pkgs {
        src = ./tests/pack;
        name = "shimeji-test-blob";
      };
    });

    apps = forAllSystems (pkgs: let
      pkg = self.packages.${pkgs.stdenv.hostPlatform.system}.wl-shimeji;
      app = name: {
        type = "app";
        program = "${pkg}/bin/${name}";
        meta.description = pkg.meta.description;
      };
    in {
      default = app "shimejictl";
      shimejictl = app "shimejictl";
      shimeji-overlayd = app "shimeji-overlayd";
    });

    checks = forAllSystems (pkgs: import ./tests {inherit pkgs self;});

    # Needs KVM: nix build .#vmTests.x86_64-linux.default
    vmTests = forAllSystems (pkgs: {default = import ./tests/vm.nix {inherit pkgs self;};});

    formatter = forAllSystems (pkgs: pkgs.alejandra);

    devShells = forAllSystems (pkgs: {
      default = pkgs.mkShell {
        packages = with pkgs; [jq git shellcheck alejandra];
      };
    });
  };
}
