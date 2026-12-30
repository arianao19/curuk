#!/bin/sh
# Install a verified Curuk release binary for the current user.
set -eu

main() {
    case "$(uname -s)/$(uname -m)" in
        Darwin/arm64|Darwin/x86_64) asset=curuk-macos-universal ;;
        Linux/aarch64|Linux/arm64) asset=curuk-linux-aarch64 ;;
        Linux/x86_64) asset=curuk-linux-x86_64 ;;
        *) echo 'No release binary for this platform. See HOWTO.md for source builds.' >&2; exit 1 ;;
    esac

    dest=${CURUK_INSTALL_DIR:-"$HOME/.local/bin"}
    case "$dest" in /*) ;; *) echo 'Use an absolute install directory.' >&2; exit 1 ;; esac
    if [ -d "$dest/curuk" ]; then
        echo "Cannot replace directory: $dest/curuk" >&2
        exit 1
    fi
    mkdir -p "$dest"
    stage=$(mktemp -d "$dest/.curuk-install.XXXXXXXX")
    trap 'rm -rf "$stage"' EXIT
    trap 'exit 1' HUP INT TERM

    release=https://github.com/arianao19/curuk/releases/latest/download
    for file in "$asset" SHA256SUMS; do
        curl --proto '=https' --proto-redir '=https' -fsSL "$release/$file" -o "$stage/$file"
    done
    # Only verify the entry for this platform. Never use paths supplied by the manifest.
    digest=$(awk -v asset="$asset" '$2 == asset { count++; print $1 } END { if (count != 1) exit 1 }' "$stage/SHA256SUMS")
    case "$digest" in ''|*[!0-9a-f]*) echo 'Invalid release checksum.' >&2; exit 1 ;; esac
    [ "${#digest}" -eq 64 ] || { echo 'Invalid release checksum length.' >&2; exit 1; }
    (
        cd "$stage"
        printf '%s  %s\n' "$digest" "$asset" > expected
        if command -v sha256sum >/dev/null 2>&1; then
            sha256sum -c expected
        else
            shasum -a 256 -c expected
        fi
    )
    chmod 755 "$stage/$asset"
    "$stage/$asset" --version || {
        echo 'This binary does not run here. See HOWTO.md for source builds.' >&2
        exit 1
    }
    mv -f "$stage/$asset" "$dest/curuk"
    printf 'Installed %s/curuk\n' "$dest"
    case ":${PATH:-}:" in *":$dest:"*) ;; *) printf 'Add %s to PATH to run curuk by name.\n' "$dest" ;; esac
}

main "$@"
