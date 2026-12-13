{
  lib,
  stdenv,
  fetchFromGitHub,
  makeWrapper,
  pkg-config,
  wayland,
  wayland-protocols,
  wayland-scanner,
  libarchive,
  uthash,
  python3,
  systemdLibs,
  # Compositor plugins to build in. Each one stays inactive unless its
  # compositor is running, so the default works everywhere.
  plugins ? ["niri" "hyprland" "kwin"],
}: let
  sources = lib.importJSON ./sources.json;
  unknown = lib.subtractLists ["niri" "hyprland" "kwin"] plugins;
  has = p: lib.elem p plugins;
in
  assert lib.assertMsg (unknown == []) "wl-shimeji: unknown plugins: ${toString unknown}";
    stdenv.mkDerivation {
      pname = "wl-shimeji";
      version = "0-unstable-${sources.date}";

      src = fetchFromGitHub {
        owner = "CluelessCatBurger";
        repo = "wl_shimeji";
        inherit (sources) rev hash;
        fetchSubmodules = true;
      };

      patches = [
        # Mascots used window and cursor positions as if the overlay started at
        # the output's corner; with a panel it is shifted by the panel's size.
        ./patches/wl_shimeji/0001-Map-window-and-cursor-positions-to-the-overlay-surfa.patch
        ./patches/wl_shimeji/0002-plugins-keep-state-valid-across-the-crash-recovery-l.patch
        ./patches/wl_shimeji/0003-shimejictl-and-spawn-fixes.patch
        # Needed for prototypes symlinked from the Nix store.
        ./patches/wl_shimeji/0004-io-follow-symlinks-when-filtering-by-file-type.patch
        # 1x1 root buffer scaled with wp_viewporter instead of a full-screen one.
        ./patches/wl_shimeji/0005-layer_surface-one-transparent-pixel-scaled-up-instea.patch
      ];

      postPatch =
        ''
          patch -p1 -d src/plugins/kwinsupport < ${./patches/kwinsupport/0001-Report-screens-work-areas-fix-KWin-6.8-and-D-Bus-set.patch}

          substituteInPlace Makefile \
            --replace-fail '$(shell which python3)' '${lib.getExe python3}'
          substituteInPlace src/shimeji-overlay.c \
            --replace-fail '"/usr/lib/wl_shimeji/"' "\"$out/lib/wl_shimeji/\""
          substituteInPlace systemd/wl_shimeji.service \
            --replace-fail /usr/bin/ "$out/bin/" \
            --replace-fail Restart=never Restart=no
        ''
        # Only the plugins asked for get built.
        + lib.optionalString (!has "kwin") ''
          rm -r src/plugins/kwinsupport
        '';

      strictDeps = true;
      nativeBuildInputs = [pkg-config wayland-scanner python3 makeWrapper];
      buildInputs =
        # wayland-scanner here too: the Makefile finds it through pkg-config.
        [wayland wayland-protocols wayland-scanner libarchive uthash (python3.withPackages (ps: [ps.pillow]))]
        ++ lib.optional (has "kwin") systemdLibs;

      # Upstream sets no optimisation level, so it builds at -O0 otherwise.
      env.NIX_CFLAGS_COMPILE = "-O2 -flto=auto";
      env.NIX_CFLAGS_LINK = "-O2 -flto=auto";
      makeFlags = ["PREFIX=$(out)"];
      enableParallelBuilding = true;

      postInstall = let
        plugin = name: ''
          $CC -Wall -Wextra -fPIC -shared \
            -I$out/include -Isrc/third_party/json.h -I${./plugins} \
            ${./plugins}/${name}.c -o $out/lib/wl_shimeji/lib${name}support.so \
            -L$out/lib -Wl,--no-as-needed -lwayland-shimeji-plugins -Wl,-rpath,$out/lib
        '';
      in
        ''
          mkdir -p $out/lib/wl_shimeji
        ''
        + lib.optionalString (has "niri") (plugin "niri")
        + lib.optionalString (has "hyprland") (plugin "hyprland")
        + lib.optionalString (has "kwin") ''
          make -C src/plugins/kwinsupport \
            BUILDDIR=$PWD/build/kwinsupport PLUGINS_OUT_DIR=$out/lib/wl_shimeji \
            CFLAGS="-I$out/include -I$PWD/src" \
            LDFLAGS="-L$out/lib -Wl,-rpath,$out/lib -Wl,-z,noexecstack"
        ''
        + ''
          # shimejictl starts the overlay itself when it isn't running.
          wrapProgram $out/bin/shimejictl --prefix PATH : $out/bin
        '';

      passthru = {inherit plugins sources;};

      meta = {
        description = "Shimeji desktop mascots for Wayland, with window interaction on niri, Hyprland and KDE";
        homepage = "https://github.com/CluelessCatBurger/wl_shimeji";
        license = lib.licenses.gpl2Only;
        platforms = lib.platforms.linux;
        mainProgram = "shimejictl";
      };
    }
