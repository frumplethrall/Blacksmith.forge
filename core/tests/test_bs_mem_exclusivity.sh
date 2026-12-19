#!/usr/bin/env bash
# Blacksmith/core/tests/test_bs_mem_exclusivity.sh
# Strict test enforcing that ALL raw memory/heap primitives (memcpy, memmove,
# memset, memcmp, bzero, malloc, calloc, realloc, free, etc.) live EXCLUSIVELY
# under bs_mem's sole raw-memory owner (core/src/bs_bellows_mem_host.c) across the
# entire repository (including all tests and headers) to protect the x18 offset
# and enforce unified memory ownership.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT_DIR"

python3 scripts/audit_bs_mem_exclusivity.py --self-test
python3 scripts/audit_bs_mem_exclusivity.py "$@"
