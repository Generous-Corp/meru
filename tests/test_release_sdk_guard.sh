#!/bin/bash
# The release script must refuse a build made against a Pulp SDK that is not
# distribution eligible, before it creates any output or reaches for signing
# credentials. Fixture caches carry the PULP_SDK_* entries a real configure writes.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
fixtures="$root/tests/fixtures/release_sdk"
check="$root/provenance/tools/check_release_sdk.sh"
release="$root/provenance/tools/release_signed.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
pass() { echo "ok: $*"; }
refusal="was built against a Pulp SDK that is not distribution eligible"

expect_refused() {
    local name=$1 dir=$2 rc=0
    bash "$check" "$dir" >"$tmp/out" 2>"$tmp/err" || rc=$?
    [[ $rc -eq 3 ]] || { fail "$name: exit $rc, expected 3"; return 0; }
    grep -qF "$refusal" "$tmp/err" || { fail "$name: refusal message missing"; cat "$tmp/err" >&2; return 0; }
    pass "$name refused (exit 3)"
}

expect_refused development "$fixtures/development"
grep -qF "PULP_SDK_PROVENANCE_KIND=development" "$tmp/err" || fail "development: kind not reported"
grep -qF "PULP_SDK_DISTRIBUTION_ELIGIBLE=FALSE" "$tmp/err" || fail "development: eligibility not reported"
expect_refused unmarked "$fixtures/unmarked"
expect_refused no-sdk-entries "$fixtures/no-sdk-entries"
grep -qF "PULP_SDK_DISTRIBUTION_ELIGIBLE=<missing>" "$tmp/err" || fail "no-sdk-entries: missing entry not reported"
expect_refused contradictory "$fixtures/contradictory"
mkdir "$tmp/empty-build"
expect_refused no-cache "$tmp/empty-build"

rc=0
bash "$check" "$fixtures/release" >"$tmp/out" 2>"$tmp/err" || rc=$?
if [[ $rc -eq 0 ]]; then pass "release accepted"; else fail "release: exit $rc, expected 0"; cat "$tmp/err" >&2; fi

# release_signed.sh itself runs the guard first: the out dir is never created
# and nothing under HOME (pulp-sign.sh, notary.env) is reached.
if command -v zsh >/dev/null 2>&1; then
    mkdir "$tmp/home"
    rc=0
    HOME="$tmp/home" zsh "$release" "$fixtures/development" 9.9.9 "$tmp/out-dir" \
        >"$tmp/out" 2>"$tmp/err" || rc=$?
    [[ $rc -eq 3 ]] || fail "release_signed.sh: exit $rc, expected 3"
    grep -qF "$refusal" "$tmp/err" || fail "release_signed.sh: refusal message missing"
    [[ ! -e "$tmp/out-dir" ]] || fail "release_signed.sh: created the out dir before refusing"
    [[ $failures -ne 0 ]] || pass "release_signed.sh refuses a development build before any output"
else
    fail "zsh is required to run release_signed.sh"
fi

if [[ $failures -ne 0 ]]; then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "all release SDK guard checks passed"
