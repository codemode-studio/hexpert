#!/bin/sh
# Installs Hexpert on Omarchy from its newest release on GitHub:
#
#   curl -fsSL https://codemode.studio/hexpert/install.sh | sh
#
# Running it again updates Hexpert. It checks the package against the release's
# checksum, then pacman installs it with everything it needs.
#
# Everything runs from main, at the end, so a download cut short runs nothing.

set -eu

releases=https://github.com/codemode-studio/hexpert/releases

fail() {
  echo "install.sh: $*" >&2
  exit 1
}

main() {
  [ "$(id -u)" != 0 ] || fail "run this as yourself, without sudo. It asks for your password when it needs it."
  if [ ! -d /usr/share/omarchy ] || ! command -v pacman >/dev/null; then
    fail "Hexpert is in beta and has only been tested on Omarchy and macOS. Nothing was installed."
  fi
  case $(uname -m) in
    x86_64 | aarch64) arch=$(uname -m) ;;
    *) fail "Hexpert is built for x86_64 and ARM64, not $(uname -m)." ;;
  esac

  if [ -z "${HEXPERT_VERSION:-}" ]; then
    latest=$(curl -fsSI "$releases/latest") || fail "couldn't reach GitHub. Check your connection and try again."
    HEXPERT_VERSION=$(printf '%s\n' "$latest" | sed -n 's|^[Ll]ocation: .*/tag/v\([0-9.]*\).*|\1|p')
    [ -n "$HEXPERT_VERSION" ] || fail "couldn't find Hexpert's newest release."
  fi
  if [ "$(pacman -Q hexpert 2>/dev/null)" = "hexpert $HEXPERT_VERSION-1" ]; then
    echo "Hexpert $HEXPERT_VERSION is already installed."
    return
  fi

  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  trap 'exit 130' INT TERM
  chmod 755 "$tmp"

  package=Hexpert-$HEXPERT_VERSION-$arch.pkg.tar.zst
  url=${HEXPERT_DOWNLOADS:-$releases/download}/v$HEXPERT_VERSION/$package
  curl -fsSL -o "$tmp/$package.sha256" "$url.sha256" || fail "Hexpert $HEXPERT_VERSION has no Omarchy package for $arch yet."
  echo "Downloading Hexpert $HEXPERT_VERSION for $arch..."
  curl -fL --progress-bar -o "$tmp/$package" "$url" || fail "couldn't download $url."
  (cd "$tmp" && sha256sum --check --status "$package.sha256") ||
    fail "the download doesn't match the release's checksum. Nothing was installed."
  echo "Checksum verified."

  sudo pacman -U --noconfirm "$tmp/$package" ||
    fail "pacman couldn't install Hexpert. Update Omarchy, then run this again."

  echo
  echo "Open Hexpert from your apps. If it was already running, quit and reopen it."
  if [ -e "$HOME/.local/bin/hexpert" ]; then
    echo "You also have a copy built from source in ~/.local/bin, which opens first. Remove it to use this one."
  fi
  echo "To update, run the same command again. To uninstall: sudo pacman -Rs hexpert"
}

main "$@"
