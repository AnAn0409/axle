#!/usr/bin/env bash
# Axle red line: business code must not spawn raw threads — use execution groups.
# Framework engine/exec/host own threads and are whitelisted (not scanned here).
set -euo pipefail
dirs=()
[ -d examples ] && dirs+=(examples)
[ -d services ] && dirs+=(services)
if [ ${#dirs[@]} -eq 0 ]; then echo "no-raw-thread: no business dirs yet, OK"; exit 0; fi
hits=$(grep -rnE 'std::thread|std::jthread|pthread_create' "${dirs[@]}" 2>/dev/null || true)
if [ -n "$hits" ]; then
  echo "ERROR: raw thread creation in business code (use execution groups):"
  echo "$hits"
  exit 1
fi
echo "no-raw-thread check: OK"
