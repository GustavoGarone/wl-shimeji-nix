# Convert a Shimeji-ee pack (zip or directory) into wl_shimeji prototypes at
# build time. The result holds one directory per mascot, Shimeji.<Name>/,
# ready to be linked into wl_shimeji's prototypes directory.
{
  lib,
  stdenvNoCC,
  unzip,
  wl-shimeji,
}: {
  src,
  name ? "shimeji-pack",
  # Patches against the pack's root (the directory holding conf/ and img/).
  patches ? [],
  postPatch ? "",
  # Mascots to convert (directory names under img/); null for all.
  only ? null,
  # The pack's root inside src, when src holds several. Found otherwise.
  root ? null,
}:
stdenvNoCC.mkDerivation {
  inherit name src patches postPatch;

  nativeBuildInputs = [unzip wl-shimeji];

  # Packs are often a zip with the pack a folder or two deep.
  postUnpack =
    if root != null
    then ''
      sourceRoot="$sourceRoot/${root}"
    ''
    else ''
      found=$(find "$sourceRoot" -type d -name conf -execdir test -d img \; -printf '%h\n' | sort | head -n1)
      if [ -z "$found" ]; then
        echo "no Shimeji-ee pack (a directory with conf/ and img/) in ${name}" >&2
        exit 1
      fi
      sourceRoot="$found"
    '';

  dontConfigure = true;

  buildPhase = ''
    runHook preBuild
    export HOME=$TMPDIR
    mkdir "$TMPDIR/out"
    # The converter asks which mascots to convert: "A" for all, or names.
    echo ${lib.escapeShellArg (
      if only == null
      then "A"
      else lib.concatStringsSep "," only
    )} | shimejictl convert -O "$TMPDIR/out" .
    runHook postBuild
  '';

  # A .wlshm file is a 512-byte header followed by a tar of the prototype.
  installPhase = ''
    runHook preInstall
    shopt -s nullglob
    packs=("$TMPDIR"/out/*.wlshm)
    if [ ''${#packs[@]} -eq 0 ]; then
      echo "conversion produced no mascots" >&2
      exit 1
    fi
    for pack in "''${packs[@]}"; do
      dir="$out/$(basename "$pack" .wlshm)"
      mkdir -p "$dir"
      tail -c +513 "$pack" | tar -x -C "$dir"
      # The converter writes its tar entries with odd modes (directories
      # without the execute bit).
      chmod -R u=rwX,go=rX "$dir"
      test -f "$dir/manifest.json"
    done
    runHook postInstall
  '';

  meta.description = "Shimeji-ee pack converted for wl_shimeji";
}
