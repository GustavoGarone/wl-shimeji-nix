#!/usr/bin/env bash
# Bump sources.json to the latest wl_shimeji commit on main.
#
# The patches in patches/ may stop applying to a new upstream commit;
# `nix build` (run by CI before anything is committed) is what checks that.
#
#   scripts/update.sh            update sources.json if main has moved
#   scripts/update.sh --check    exit 1 if an update is available, 0 otherwise
#   scripts/update.sh --dry-run  print what would change, write nothing
#
# Needs: git, jq, nix.
set -euo pipefail

repo=https://github.com/CluelessCatBurger/wl_shimeji
sources="$(cd "$(dirname "$0")/.." && pwd)/sources.json"

check=0 dry_run=0
for arg in "$@"; do
  case "$arg" in
    --check) check=1 ;;
    --dry-run) dry_run=1 ;;
    *) echo "unknown argument: $arg" >&2; exit 2 ;;
  esac
done

log() { echo "$@" >&2; }

output() {
  if [ -n "${GITHUB_OUTPUT:-}" ]; then echo "$1=$2" >> "$GITHUB_OUTPUT"; fi
}

rev=$(git ls-remote "$repo" refs/heads/main | cut -f1)
if ! [[ "$rev" =~ ^[0-9a-f]{40}$ ]]; then
  log "unexpected answer for refs/heads/main: '$rev'"; exit 1
fi

current=$(jq -r '.rev' "$sources")
output old "${current:0:7}"
output new "${rev:0:7}"

if [ "$rev" = "$current" ]; then
  log "up to date: $current"
  output updated false
  exit 0
fi

if [ "$check" = 1 ]; then
  log "update available: ${current:0:7} -> ${rev:0:7}"
  exit 1
fi

# Same NAR hash as fetchFromGitHub { fetchSubmodules = true; }.
prefetch=$(nix --extra-experimental-features 'nix-command flakes' flake prefetch --json \
  "git+$repo?rev=$rev&submodules=1")
hash=$(jq -r '.hash' <<< "$prefetch")
modified=$(jq -r '.locked.lastModified' <<< "$prefetch")
if ! [[ "$hash" =~ ^sha256-[A-Za-z0-9+/]{43}=$ ]]; then
  log "malformed hash: $hash"; exit 1
fi
if ! [[ "$modified" =~ ^[0-9]+$ ]]; then
  log "malformed lastModified: $modified"; exit 1
fi
date=$(date -u -d "@$modified" +%Y-%m-%d)

log "updating: ${current:0:7} -> ${rev:0:7} ($date)"
if [ "$dry_run" = 1 ]; then
  jq -n --arg r "$rev" --arg h "$hash" --arg d "$date" '{rev: $r, hash: $h, date: $d}' >&2
  output updated false
  exit 0
fi

tmp=$(mktemp)
jq --arg r "$rev" --arg h "$hash" --arg d "$date" '.rev = $r | .hash = $h | .date = $d' "$sources" > "$tmp"
cat "$tmp" > "$sources"
rm "$tmp"
output updated true
