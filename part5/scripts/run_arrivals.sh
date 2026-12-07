#!/usr/bin/env bash
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
exec "${PARKING_UDP_BIN:-$ROOT/build/bin/part5}/parking_arrivals" "$@"
