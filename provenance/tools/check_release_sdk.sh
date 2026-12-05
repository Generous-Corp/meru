#!/bin/bash
# Refuse a build tree made against a Pulp SDK that may not be distributed.
# Usage: check_release_sdk.sh <build-dir>
#
# find_package(Pulp) caches the SDK's resolved provenance contract in the
# consumer's CMakeCache.txt. Only a release-kind SDK sets
# PULP_SDK_DISTRIBUTION_ELIGIBLE to TRUE; development, source-install and
# unmarked SDKs leave it FALSE. Missing entries (no cache, or an SDK too old
# to record them) are refused as well, because eligibility cannot be shown.
# Exit codes: 0 eligible, 2 usage, 3 refused.
set -euo pipefail
if [[ $# -ne 1 ]]; then
    echo "Usage: $0 <build-dir>" >&2
    exit 2
fi
build=$1
cache="$build/CMakeCache.txt"

entry() {
    # Prints the value of one INTERNAL cache entry, or nothing when absent.
    [[ -f "$cache" ]] || return 0
    sed -n "s/^$1:INTERNAL=//p" "$cache" | tail -n 1
}

kind=$(entry PULP_SDK_PROVENANCE_KIND)
eligible=$(entry PULP_SDK_DISTRIBUTION_ELIGIBLE)
development=$(entry PULP_SDK_DEVELOPMENT)

if [[ "$kind" == "release" && "$eligible" == "TRUE" && "$development" == "FALSE" ]]; then
    exit 0
fi

echo "release_signed.sh: $build was built against a Pulp SDK that is not distribution eligible" >&2
if [[ ! -f "$cache" ]]; then
    echo "  no CMakeCache.txt in $build" >&2
else
    echo "  PULP_SDK_PROVENANCE_KIND=${kind:-<missing>}" >&2
    echo "  PULP_SDK_DISTRIBUTION_ELIGIBLE=${eligible:-<missing>}" >&2
    echo "  PULP_SDK_DEVELOPMENT=${development:-<missing>}" >&2
fi
echo "  Rebuild against a release Pulp SDK before signing." >&2
exit 3
