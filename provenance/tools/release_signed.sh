#!/bin/zsh
# Sign, package, notarize and staple one installer set from a build directory.
# Usage: release_signed.sh <build-dir> <version> <out-dir>
# Secrets come from ~/.config/pulp (pulp-sign.sh + secrets/notary.env); nothing
# here prompts. The out dir must be new or empty, so everything signed and
# packaged comes from this invocation.
set -euo pipefail
BUILD=${1:?build dir}; VERSION=${2:?version}; OUT=${3:?out dir}
HERE=${0:a:h}
NAMES=("Meru" "Meru FX")
typeset -a SOURCES STAGED
for n in "${NAMES[@]}"; do
  SOURCES+=("$BUILD/$n.app" "$BUILD/AU/$n.component" "$BUILD/VST3/$n.vst3" "$BUILD/CLAP/$n.clap")
done
# Refuse before touching the out dir or any signing credentials: the cache and
# every bundle's own build record must name the same release SDK.
bash "$HERE/check_release_sdk.sh" "$BUILD" "${SOURCES[@]}"
if [[ -e "$OUT" ]]; then
  if [[ ! -d "$OUT" ]] || [[ -n "$(ls -A "$OUT")" ]]; then
    echo "release_signed.sh: $OUT must be a new or empty directory" >&2
    exit 4
  fi
fi
STAGE="$OUT/signed-stage"
mkdir -p "$STAGE/AU" "$STAGE/VST3" "$STAGE/CLAP" "$OUT/signed"
PKG="$OUT/signed/Meru-$VERSION.pkg"
for src in "${SOURCES[@]}"; do
  dest="$STAGE/${src#$BUILD/}"
  ditto "$src" "$dest"
  STAGED+=("$dest")
done
~/.config/pulp/pulp-sign.sh "${STAGED[@]}"
for b in "${STAGED[@]}"; do
  codesign --verify --deep --strict "$b"
  echo "verified: $(basename "$b")"
done
"$HERE/build_test_pkg.sh" "$STAGE" "$VERSION" "$OUT/signed"
if [[ ! -f "$PKG" ]]; then
  echo "release_signed.sh: build_test_pkg.sh did not produce $PKG" >&2
  exit 1
fi
~/.config/pulp/pulp-sign.sh --installer "$PKG"
set -a; . ~/.config/pulp/secrets/notary.env; set +a
xcrun notarytool submit "$PKG" --key "$PULP_NOTARY_KEY_PATH" --key-id "$PULP_NOTARY_KEY_ID" \
  --issuer "$PULP_NOTARY_ISSUER_ID" --wait
xcrun stapler staple "$PKG"
spctl --assess --type install -v "$PKG"
shasum -a 256 "$PKG"
ls -la "$PKG"
