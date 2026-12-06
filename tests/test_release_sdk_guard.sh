#!/bin/bash
# check_release_sdk.sh must refuse a build tree, or bundles from it, made
# against a Pulp SDK that is not distribution eligible. Fixture caches carry
# the PULP_SDK_* entries a real configure writes; single-field variants are
# derived from the release fixture so each predicate has its own failing case.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
fixtures="$root/tests/fixtures/release_sdk"
check="$root/provenance/tools/check_release_sdk.sh"
release_cache="$fixtures/release/CMakeCache.txt"
release_sha=0123456789abcdef0123456789abcdef01234567
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
pass() { echo "ok: $*"; }
refusal="was built against a Pulp SDK that is not distribution eligible"

expect_refused() {
    local name=$1 dir=$2 rc=0
    shift 2
    bash "$check" "$dir" "$@" >"$tmp/out" 2>"$tmp/err" || rc=$?
    if [[ $rc -ne 3 ]]; then fail "$name: exit $rc, expected 3"; cat "$tmp/err" >&2; return 0; fi
    grep -qF "$refusal" "$tmp/err" || { fail "$name: refusal message missing"; cat "$tmp/err" >&2; return 0; }
    pass "$name refused (exit 3)"
}

expect_accepted() {
    local name=$1 dir=$2 rc=0
    shift 2
    bash "$check" "$dir" "$@" >"$tmp/out" 2>"$tmp/err" || rc=$?
    if [[ $rc -eq 0 ]]; then pass "$name accepted"; else fail "$name: exit $rc, expected 0"; cat "$tmp/err" >&2; fi
}

# A build dir whose cache is the release fixture passed through a sed program.
variant() {
    local name=$1 program=$2
    mkdir -p "$tmp/$name"
    sed -e "$program" "$release_cache" >"$tmp/$name/CMakeCache.txt"
    cmp -s "$release_cache" "$tmp/$name/CMakeCache.txt" && fail "$name: variant is identical to the release fixture"
    echo "$tmp/$name"
}

# A bundle whose build record names an SDK kind and commit.
bundle() {
    local path=$1 kind=$2 sha=$3
    mkdir -p "$path/Contents/Resources"
    cat >"$path/Contents/Resources/pulp-build-info.json" <<JSON
{
  "schema": "pulp.build-info.v1",
  "pulp_sdk": {
    "version": "9.9.9",
    "provenance_kind": "$kind",
    "source_git_sha": "$sha"
  }
}
JSON
}

expect_accepted release "$fixtures/release"

# Each predicate fails on its own, everything else as in the release fixture.
expect_refused kind-development "$(variant kind-development 's/^PULP_SDK_PROVENANCE_KIND:INTERNAL=.*/PULP_SDK_PROVENANCE_KIND:INTERNAL=development/')"
grep -qF "PULP_SDK_PROVENANCE_KIND=development" "$tmp/err" || fail "kind-development: kind not reported"
expect_refused eligible-false "$(variant eligible-false 's/^PULP_SDK_DISTRIBUTION_ELIGIBLE:INTERNAL=.*/PULP_SDK_DISTRIBUTION_ELIGIBLE:INTERNAL=FALSE/')"
grep -qF "PULP_SDK_DISTRIBUTION_ELIGIBLE=FALSE" "$tmp/err" || fail "eligible-false: eligibility not reported"
expect_refused development-true "$(variant development-true 's/^PULP_SDK_DEVELOPMENT:INTERNAL=.*/PULP_SDK_DEVELOPMENT:INTERNAL=TRUE/')"
expect_refused sha-empty "$(variant sha-empty 's/^PULP_SDK_SOURCE_GIT_SHA:INTERNAL=.*/PULP_SDK_SOURCE_GIT_SHA:INTERNAL=/')"

# Each required entry missing on its own.
for key in PULP_SDK_PROVENANCE_KIND PULP_SDK_DISTRIBUTION_ELIGIBLE PULP_SDK_DEVELOPMENT PULP_SDK_SOURCE_GIT_SHA; do
    expect_refused "missing-$key" "$(variant "missing-$key" "/^$key:/d")"
    grep -qF "$key=<missing>" "$tmp/err" || fail "missing-$key: missing entry not reported"
done

# Duplicates are refused even when the last definition looks eligible.
dup="$tmp/duplicate-last-eligible"
mkdir -p "$dup"
{
    echo "PULP_SDK_PROVENANCE_KIND:INTERNAL=development"
    echo "PULP_SDK_DISTRIBUTION_ELIGIBLE:INTERNAL=FALSE"
    echo "PULP_SDK_DEVELOPMENT:INTERNAL=TRUE"
    cat "$release_cache"
} >"$dup/CMakeCache.txt"
expect_refused duplicate-last-eligible "$dup"
grep -qF "PULP_SDK_PROVENANCE_KIND is defined 2 times" "$tmp/err" || fail "duplicate-last-eligible: duplicate not reported"
expect_refused duplicate-identical "$(variant duplicate-identical '/^PULP_SDK_DISTRIBUTION_ELIGIBLE:/p')"
expect_refused duplicate-other-type "$(variant duplicate-other-type '/^PULP_SDK_DEVELOPMENT:/{p;s/:INTERNAL=/:BOOL=/;}')"
expect_refused wrong-type "$(variant wrong-type 's/^PULP_SDK_DISTRIBUTION_ELIGIBLE:INTERNAL=/PULP_SDK_DISTRIBUTION_ELIGIBLE:BOOL=/')"

# The checked-in non-release fixtures.
expect_refused development "$fixtures/development"
expect_refused unmarked "$fixtures/unmarked"
expect_refused contradictory "$fixtures/contradictory"
expect_refused no-sdk-entries "$fixtures/no-sdk-entries"
mkdir "$tmp/empty-build"
expect_refused no-cache "$tmp/empty-build"

# Bundles must have been linked against the SDK the cache names: an eligible
# cache next to bundles from an earlier build is refused.
bundle "$tmp/b/good.vst3" release "$release_sha"
bundle "$tmp/b/good.clap" release "$release_sha"
bundle "$tmp/b/stale-dev.vst3" development 4be706c92917e45e2f1f7db8074b6aa31aec942c
bundle "$tmp/b/dev-same-sha.vst3" development "$release_sha"
bundle "$tmp/b/other-release.vst3" release fedcba9876543210fedcba9876543210fedcba98
bundle "$tmp/b/no-sha.vst3" release ""
mkdir -p "$tmp/b/no-record.vst3/Contents/Resources"
mkdir -p "$tmp/b/duplicate-record.vst3/Contents/Resources"
cat >"$tmp/b/duplicate-record.vst3/Contents/Resources/pulp-build-info.json" <<JSON
{"pulp_sdk": {"provenance_kind": "development", "source_git_sha": "4be706c92917e45e2f1f7db8074b6aa31aec942c"},
 "pulp_sdk": {"provenance_kind": "release", "source_git_sha": "$release_sha"}}
JSON
expect_accepted release-bundles "$fixtures/release" "$tmp/b/good.vst3" "$tmp/b/good.clap"
expect_refused stale-development-bundle "$fixtures/release" "$tmp/b/good.vst3" "$tmp/b/stale-dev.vst3"
grep -qF "stale-dev.vst3 was linked against a development SDK" "$tmp/err" || fail "stale-development-bundle: bundle not named"
expect_refused development-bundle-same-sha "$fixtures/release" "$tmp/b/dev-same-sha.vst3"
expect_refused other-release-bundle "$fixtures/release" "$tmp/b/other-release.vst3"
expect_refused bundle-without-sdk-sha "$fixtures/release" "$tmp/b/no-sha.vst3"
expect_refused bundle-without-record "$fixtures/release" "$tmp/b/no-record.vst3"
expect_refused bundle-with-duplicate-keys "$fixtures/release" "$tmp/b/duplicate-record.vst3"
expect_refused missing-bundle "$fixtures/release" "$tmp/b/absent.vst3"

if [[ $failures -ne 0 ]]; then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "all release SDK guard checks passed"
