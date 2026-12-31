#!/bin/sh
# Run without network access or changes to the user's installation.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/mock" "$tmp/release"
export CURUK_INSTALL_DIR="$tmp/bin with spaces" FIXTURES="$tmp/release"
PATH="$tmp/mock:$PATH"
export PATH

cat > "$tmp/mock/uname" <<'EOF'
#!/bin/sh
case "$1" in -s) echo "$TEST_OS" ;; -m) echo "$TEST_ARCH" ;; *) exit 1 ;; esac
EOF
cat > "$tmp/mock/curl" <<'EOF'
#!/bin/sh
set -eu
while [ "$#" -gt 0 ]; do
    case "$1" in
        https://github.com/arianao19/curuk/releases/latest/download/*) asset=${1##*/} ;;
        -o) shift; dest=$1 ;;
    esac
    shift
done
cp "$FIXTURES/$asset" "$dest"
EOF
chmod +x "$tmp/mock/"*
for platform in 'Darwin arm64 curuk-macos-universal' 'Darwin x86_64 curuk-macos-universal' \
    'Linux aarch64 curuk-linux-aarch64' 'Linux x86_64 curuk-linux-x86_64'; do
    # shellcheck disable=SC2086
    set -- $platform
    export TEST_OS="$1" TEST_ARCH="$2"
    asset=$3
    printf '#!/bin/sh\necho %s\n' "$asset" > "$FIXTURES/$asset"
    (cd "$FIXTURES" && shasum -a 256 "$asset") > "$FIXTURES/SHA256SUMS"
    sh "$root/install.sh"
    [ "$("$CURUK_INSTALL_DIR/curuk")" = "$asset" ]
done

expect_failure() {
    if sh "$root/install.sh"; then echo 'Unexpected success' >&2; exit 1; fi
    [ "$("$CURUK_INSTALL_DIR/curuk")" = curuk-linux-x86_64 ]
}
printf '#!/bin/sh\nexit 127\n' > "$FIXTURES/$asset"
(cd "$FIXTURES" && shasum -a 256 "$asset") > "$FIXTURES/SHA256SUMS"
expect_failure
printf '#!/bin/sh\necho damaged\n' > "$FIXTURES/$asset" # runs, so only the checksum can stop it
expect_failure
rm "$FIXTURES/SHA256SUMS"
expect_failure
TEST_OS=FreeBSD
expect_failure
echo 'Installer checks passed.'
