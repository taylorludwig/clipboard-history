#!/bin/bash
# Paste (or just copy) a history entry from the alanfortlink.clipboard store.
# Usage: paste-entry.sh <entry-id> [--copy-only]
set -euo pipefail

STATE="$HOME/.local/state/omarchy/clipboard-history-rich.json"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ID="${1:-}"
MODE="${2:-}"

[[ -n $ID && -r $STATE ]] || exit 0

entry=$(jq -c --arg id "$ID" '[.[] | select(.id == $id)][0]' "$STATE") || exit 0
[[ $entry != "null" && -n $entry ]] || exit 0

type=$(jq -r '.type' <<<"$entry")

# Path to the rich-copy helper, built from rich-copy.c on first use and again
# when the source changes. Prints nothing when it can't be built (no cc or
# wayland-scanner), and the caller falls back to plain wl-copy.
rich_copy_bin() {
  local src="$DIR/rich-copy.c" out="${XDG_CACHE_HOME:-$HOME/.cache}/alanfortlink.clipboard"
  local bin="$out/rich-copy" xml=/usr/share/wayland-protocols/staging/ext-data-control/ext-data-control-v1.xml
  if [[ ! -x $bin || $src -nt $bin ]]; then
    command -v cc >/dev/null && command -v wayland-scanner >/dev/null && [[ -r $xml ]] || return 0
    mkdir -p "$out"
    wayland-scanner client-header "$xml" "$out/ext-data-control-v1-client-protocol.h" &&
      wayland-scanner private-code "$xml" "$out/ext-data-control-v1-protocol.c" &&
      cc -O2 -I"$out" -o "$bin.tmp" "$src" "$out/ext-data-control-v1-protocol.c" -lwayland-client &&
      mv "$bin.tmp" "$bin" || return 0
  fi
  echo "$bin"
}

# Put a text entry back with every type it was copied with (text/html etc.),
# so a link copied in Slack pastes as a link. Returns non-zero when the entry
# has no rich types or the helper is missing. Leaves out pid/<n>, the marker
# GPUI apps (Herdr, Zed) put on their own copies: offered back, it makes the
# app paste its last internal copy instead of this entry.
copy_rich() {
  local rich bin tmp i=0 mime
  rich=$(jq -r '.rich // empty' <<<"$entry")
  [[ -n $rich && -r $rich ]] || return 1
  bin=$(rich_copy_bin)
  [[ -n $bin ]] || return 1
  tmp=$(mktemp -d)
  jq -j '.text' <<<"$entry" >"$tmp/text"
  local args=()
  for mime in 'text/plain;charset=utf-8' text/plain UTF8_STRING STRING TEXT; do
    args+=("$mime" "$tmp/text")
  done
  while IFS= read -r mime; do
    jq -r --arg m "$mime" '.[$m]' "$rich" | base64 -d >"$tmp/$i" || continue
    args+=("$mime" "$tmp/$i")
    i=$((i + 1))
  done < <(jq -r 'keys[] | select(startswith("pid/") | not)' "$rich")
  # rich-copy reads every file before it forks, so the files can go now.
  "$bin" "${args[@]}"
  local rc=$?
  rm -rf "$tmp"
  return $rc
}

case "$type" in
  image)
    path=$(jq -r '.path' <<<"$entry")
    mime=$(jq -r '.mime // "image/png"' <<<"$entry")
    [[ -r $path ]] || exit 0
    wl-copy --type "$mime" <"$path"
    ;;
  files)
    while IFS= read -r p; do
      printf 'file://%s\n' "$(python3 -c 'import sys, urllib.parse; print(urllib.parse.quote(sys.argv[1]))' "$p")"
    done < <(jq -r '.paths[]' <<<"$entry") | wl-copy --type text/uri-list
    ;;
  *)
    copy_rich || jq -j '.text' <<<"$entry" | wl-copy
    ;;
esac

[[ $MODE == "--copy-only" ]] && exit 0

# Give the layer surface a moment to close and focus to fall back to the
# previously-focused window, then paste via the universal Shift+Insert.
sleep 0.15
wtype -M shift -k Insert -m shift 2>/dev/null || true
