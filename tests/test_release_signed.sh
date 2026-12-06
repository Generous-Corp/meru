#!/bin/bash
# release_signed.sh end to end with every signing, packaging and notarization
# tool stubbed: HOME points at a fake ~/.config/pulp and PATH puts stub
# codesign, pkgbuild, productbuild, xcrun and spctl first. Each stub records
# that it ran, so the test can show how far the script got. macOS only: the
# script is zsh and copies bundles with ditto.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
fixtures="$root/tests/fixtures/release_sdk"
release="$root/provenance/tools/release_signed.sh"
release_sha=0123456789abcdef0123456789abcdef01234567
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
pass() { echo "ok: $*"; }
refusal="was built against a Pulp SDK that is not distribution eligible"

for tool in zsh ditto; do
    command -v "$tool" >/dev/null 2>&1 || { echo "FAIL: $tool is required" >&2; exit 1; }
done

# Stubs. Each appends its name and arguments to $MARKS/<name>.
stubs="$tmp/stubs"
mkdir -p "$stubs"
for tool in codesign pkgbuild productbuild xcrun spctl; do
    cat >"$stubs/$tool" <<'STUB'
#!/bin/bash
name=$(basename "$0")
echo "$name $*" >>"$MARKS/$name"
case $name in
    codesign) exit "${CODESIGN_VERIFY_STATUS:-0}" ;;
    productbuild) : >"${@: -1}" ;;
esac
exit 0
STUB
    chmod +x "$stubs/$tool"
done

make_home() {
    local home=$1
    mkdir -p "$home/.config/pulp/secrets"
    cat >"$home/.config/pulp/pulp-sign.sh" <<'STUB'
#!/bin/bash
echo "pulp-sign.sh $*" >>"$MARKS/pulp-sign"
STUB
    chmod +x "$home/.config/pulp/pulp-sign.sh"
    printf 'PULP_NOTARY_KEY_PATH=/dev/null\nPULP_NOTARY_KEY_ID=id\nPULP_NOTARY_ISSUER_ID=issuer\n' \
        >"$home/.config/pulp/secrets/notary.env"
}

# A build dir with the release cache and the eight bundles release_signed.sh
# ships, each recording the given SDK kind.
make_build() {
    local build=$1 kind=$2 n b
    mkdir -p "$build"
    cp "$fixtures/release/CMakeCache.txt" "$build/CMakeCache.txt"
    for n in "Meru" "Meru FX"; do
        for b in "$n.app" "AU/$n.component" "VST3/$n.vst3" "CLAP/$n.clap"; do
            mkdir -p "$build/$b/Contents/Resources"
            printf '{"pulp_sdk": {"provenance_kind": "%s", "source_git_sha": "%s"}}\n' \
                "$kind" "$release_sha" >"$build/$b/Contents/Resources/pulp-build-info.json"
        done
    done
}

# run <case> <build> <out> [env...]: runs release_signed.sh with fresh marks.
run() {
    local name=$1 build=$2 out=$3
    shift 3
    rc=0
    rm -rf "$tmp/marks-$name"
    mkdir -p "$tmp/marks-$name"
    env HOME="$tmp/home" MARKS="$tmp/marks-$name" PATH="$stubs:$PATH" "$@" \
        zsh "$release" "$build" 9.9.9 "$out" >"$tmp/$name.out" 2>"$tmp/$name.err" || rc=$?
    marks="$tmp/marks-$name"
}

make_home "$tmp/home"
make_build "$tmp/build-release" release
make_build "$tmp/build-stale" development

# Positive control: with every tool succeeding the script runs to the end.
run complete "$tmp/build-release" "$tmp/out-complete"
if [[ $rc -eq 0 && -s "$marks/xcrun" && -f "$tmp/out-complete/signed/Meru-9.9.9.pkg" ]]; then
    pass "release build signs, packages and notarizes"
else
    fail "complete: exit $rc"; cat "$tmp/complete.err" >&2
fi
[[ $(grep -c -- '--verify' "$marks/codesign" 2>/dev/null) -eq 8 ]] || fail "complete: expected 8 signature verifications"

# A failed signature verification stops before packaging and notarization.
run verify-fails "$tmp/build-release" "$tmp/out-verify" CODESIGN_VERIFY_STATUS=1
if [[ $rc -ne 0 && -s "$marks/codesign" && -s "$marks/pulp-sign" \
    && ! -e "$marks/pkgbuild" && ! -e "$marks/productbuild" && ! -e "$marks/xcrun" ]]; then
    pass "failed verification stops before packaging (exit $rc)"
else
    fail "verify-fails: exit $rc, marks: $(ls "$marks" | tr '\n' ' ')"
fi

# An eligible cache beside bundles from an earlier development build.
run stale "$tmp/build-stale" "$tmp/out-stale"
if [[ $rc -eq 3 && ! -e "$tmp/out-stale" && ! -e "$marks/pulp-sign" ]] && grep -qF "$refusal" "$tmp/stale.err"; then
    pass "stale bundles refused before any output"
else
    fail "stale: exit $rc"; cat "$tmp/stale.err" >&2
fi

# A development build is refused before the out dir or credentials are touched.
run development "$fixtures/development" "$tmp/out-dev"
if [[ $rc -eq 3 && ! -e "$tmp/out-dev" && ! -e "$marks/pulp-sign" ]] && grep -qF "$refusal" "$tmp/development.err"; then
    pass "development build refused before any output"
else
    fail "development: exit $rc"; cat "$tmp/development.err" >&2
fi

# A nonempty out dir is refused and left as it was.
mkdir -p "$tmp/out-used/signed"
echo old >"$tmp/out-used/signed/Meru-9.9.9.pkg"
run nonempty "$tmp/build-release" "$tmp/out-used"
if [[ $rc -eq 4 && ! -e "$marks/pulp-sign" && ! -e "$tmp/out-used/signed-stage" \
    && $(cat "$tmp/out-used/signed/Meru-9.9.9.pkg") == old ]]; then
    pass "nonempty out dir refused and untouched"
else
    fail "nonempty: exit $rc"; cat "$tmp/nonempty.err" >&2
fi

# An existing empty out dir is accepted.
mkdir "$tmp/out-empty"
run empty "$tmp/build-release" "$tmp/out-empty"
[[ $rc -eq 0 ]] && pass "empty out dir accepted" || { fail "empty: exit $rc"; cat "$tmp/empty.err" >&2; }

if [[ $failures -ne 0 ]]; then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "all release_signed.sh checks passed"
