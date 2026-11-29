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
