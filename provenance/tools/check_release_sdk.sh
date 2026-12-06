#!/bin/bash
# Refuse a build tree, or bundles from it, made against a Pulp SDK that may not
# be distributed.
# Usage: check_release_sdk.sh <build-dir> [bundle ...]
#
# find_package(Pulp) caches the SDK's resolved provenance contract in the
# consumer's CMakeCache.txt. Only a release-kind SDK sets
# PULP_SDK_DISTRIBUTION_ELIGIBLE to TRUE; development, source-install and
# unmarked SDKs leave it FALSE. Each required entry must appear exactly once:
# a missing entry (no cache, or an SDK too old to record it) or a repeated one
# is refused, because eligibility cannot be shown.
#
# The cache describes the current configuration, not the binaries already on
# disk. Reconfiguring against a release SDK without rebuilding leaves bundles
# linked against the old SDK. So every bundle named after the build dir must
# carry its own Contents/Resources/pulp-build-info.json, written when the
# bundle was linked, naming a release SDK with the same source commit as the
# cache.
# Exit codes: 0 eligible, 2 usage, 3 refused.
set -euo pipefail
if [[ $# -lt 1 ]]; then
    echo "Usage: $0 <build-dir> [bundle ...]" >&2
    exit 2
fi
build=$1
shift
cache="$build/CMakeCache.txt"
keys="PULP_SDK_PROVENANCE_KIND PULP_SDK_DISTRIBUTION_ELIGIBLE PULP_SDK_DEVELOPMENT PULP_SDK_SOURCE_GIT_SHA"

refuse() {
    echo "release_signed.sh: $build was built against a Pulp SDK that is not distribution eligible" >&2
    local line
    for line in "$@"; do
        echo "  $line" >&2
    done
    echo "  Rebuild against a release Pulp SDK before signing." >&2
    exit 3
}

[[ -f "$cache" ]] || refuse "no CMakeCache.txt in $build"

# One pass over the cache. For each required key print
# "<key> <count> <type> <value>", where count is how many lines define the key
# under any type and type/value come from the single definition.
parsed=$(awk -v keys="$keys" '
    BEGIN { n = split(keys, k, " "); for (i = 1; i <= n; i++) want[k[i]] = 1 }
    {
        eq = index($0, "=")
        if (eq == 0) next
        lhs = substr($0, 1, eq - 1)
        colon = index(lhs, ":")
        name = colon ? substr(lhs, 1, colon - 1) : lhs
        if (!(name in want)) next
        count[name]++
        type[name] = colon ? substr(lhs, colon + 1) : ""
        value[name] = substr($0, eq + 1)
    }
    END {
        for (i = 1; i <= n; i++) {
            name = k[i]
            printf "%s %d %s %s\n", name, count[name] + 0, \
                (type[name] == "" ? "-" : type[name]), value[name]
        }
    }' "$cache")

kind=""; eligible=""; development=""; sdk_sha=""
problems=()
while read -r name count type value; do
    if [[ $count -eq 0 ]]; then
        problems+=("$name=<missing>")
        continue
    fi
    if [[ $count -ne 1 ]]; then
        problems+=("$name is defined $count times")
        continue
    fi
    if [[ "$type" != "INTERNAL" ]]; then
        problems+=("$name has type $type, expected INTERNAL")
        continue
    fi
    case $name in
        PULP_SDK_PROVENANCE_KIND) kind=$value ;;
        PULP_SDK_DISTRIBUTION_ELIGIBLE) eligible=$value ;;
        PULP_SDK_DEVELOPMENT) development=$value ;;
        PULP_SDK_SOURCE_GIT_SHA) sdk_sha=$value ;;
    esac
done <<EOF
$parsed
EOF

if [[ ${#problems[@]} -ne 0 ]]; then
    refuse "${problems[@]}"
fi
if [[ "$kind" != "release" || "$eligible" != "TRUE" || "$development" != "FALSE" || -z "$sdk_sha" ]]; then
    refuse "PULP_SDK_PROVENANCE_KIND=${kind:-<empty>}" \
        "PULP_SDK_DISTRIBUTION_ELIGIBLE=${eligible:-<empty>}" \
        "PULP_SDK_DEVELOPMENT=${development:-<empty>}" \
        "PULP_SDK_SOURCE_GIT_SHA=${sdk_sha:-<empty>}"
fi

# The build record of each bundle must name the SDK the cache names.
for bundle in "$@"; do
    record="$bundle/Contents/Resources/pulp-build-info.json"
    [[ -f "$record" ]] || refuse "$bundle has no pulp-build-info.json"
    rc=0
    sdk=$(python3 -I -c '
import json, sys

def no_duplicates(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise ValueError("duplicate key " + key)
        seen[key] = value
    return seen

with open(sys.argv[1], encoding="utf-8") as f:
    info = json.load(f, object_pairs_hook=no_duplicates)
sdk = info["pulp_sdk"]
print(sdk["provenance_kind"] or "", sdk["source_git_sha"] or "")
' "$record" 2>/dev/null) || rc=$?
    [[ $rc -eq 0 ]] || refuse "$record is not a readable Pulp build record"
    record_kind=${sdk%% *}
    record_sha=${sdk#* }
    if [[ "$record_kind" != "release" || "$record_sha" != "$sdk_sha" ]]; then
        refuse "$bundle was linked against a ${record_kind:-<unknown>} SDK at ${record_sha:-<unknown>}" \
            "the build cache names release SDK $sdk_sha; rebuild before signing"
    fi
done
exit 0
