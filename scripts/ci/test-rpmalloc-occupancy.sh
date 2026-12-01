#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
"${CC:-cc}" -std=gnu11 -O2 -pthread -DENABLE_STATISTICS=1 \
  -DRPMALLOC_FIRST_CLASS_HEAPS=1 -DSTAR_SYSTEM_FAMILY_MOBILE \
  -I"$root/source/extern" "$root/source/test/rpmalloc_occupancy_test.c" \
  -o "$tmp/rpmalloc_occupancy_test"
timeout 15s "$tmp/rpmalloc_occupancy_test"
# Android cache caps: the global cache must hold every class's limit.
"${CC:-cc}" -std=gnu11 -O2 -pthread -DSTAR_SYSTEM_FAMILY_MOBILE \
  -DSTAR_SYSTEM_ANDROID -DRPMALLOC_FIRST_CLASS_HEAPS=1 \
  -I"$root/source/extern" "$root/source/test/rpmalloc_global_cache_test.c" \
  -o "$tmp/rpmalloc_global_cache_test"
timeout 15s "$tmp/rpmalloc_global_cache_test"
