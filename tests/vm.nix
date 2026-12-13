# End to end: headless sway, the NixOS module and the test mascot. Passes when
# the mascot shows up on a screenshot. Needs KVM (exposed as vmTests, not as
# a check, so `nix flake check` works without it).
{
  pkgs,
  self,
}: let
  system = pkgs.stdenv.hostPlatform.system;
in
  pkgs.testers.runNixOSTest {
    name = "wl-shimeji";

    nodes.machine = {pkgs, ...}: {
      imports = [self.nixosModules.default];

      users.users.alice = {
        isNormalUser = true;
        uid = 1000;
        linger = true;
      };

      programs.sway.enable = true;
      environment.systemPackages = [pkgs.grim pkgs.imagemagick];
      virtualisation.memorySize = 1536;

      services.wl-shimeji = {
        enable = true;
        mascots = [self.packages.${system}.test-mascot];
        settings.layer = "overlay";
      };
    };

    testScript = ''
      import shlex

      def user(cmd):
          env = "XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus"
          return "su alice -c " + shlex.quote(f"{env} {cmd}")

      machine.wait_for_unit("multi-user.target")
      machine.wait_for_unit("user@1000.service")
      machine.wait_for_unit("wl-shimeji.socket", "alice")

      machine.succeed(user(
          "systemd-run --user --unit=sway"
          " --setenv=WLR_BACKENDS=headless --setenv=WLR_LIBINPUT_NO_DEVICES=1"
          " --setenv=WLR_RENDERER=pixman --setenv=WLR_HEADLESS_OUTPUTS=1"
          " sway --config /dev/null"
      ))
      machine.wait_until_succeeds("ls /run/user/1000/wayland-*[0-9]")
      display = machine.succeed("basename $(ls /run/user/1000/wayland-*[0-9] | head -n1)").strip()

      # What a compositor's session setup would do.
      machine.succeed(user(f"systemctl --user set-environment WAYLAND_DISPLAY={display}"))
      machine.succeed(user("systemctl --user start wl-shimeji-summon.service"))
      machine.wait_until_succeeds(user("systemctl --user is-active wl-shimeji.service"))

      # The test mascot is an orange blob (#e07030): wait until it's drawn.
      machine.wait_until_succeeds(user(
          f"WAYLAND_DISPLAY={display} grim /tmp/shot.png"
          " && test $(magick /tmp/shot.png -alpha off -fuzz 8% -fill white -opaque '#e07030'"
          " -fill black +opaque white -format '%[fx:int(mean*w*h)]' info:) -gt 100"
      ), timeout=180)
      machine.copy_from_machine("/tmp/shot.png")

      # It's a link to the store, and the overlay outlives the summon unit.
      machine.succeed("test -L /home/alice/.local/share/wl_shimeji/shimejis/Shimeji.Blob")
      machine.succeed(user("systemctl --user is-active wl-shimeji.service"))
    '';
  }
