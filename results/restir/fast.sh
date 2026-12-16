#!/usr/bin/env bash
# Rotate shared, full ReSTIR and 2 × 2 ReSTIR across views.
set -euo pipefail
exec bash "$(dirname "$0")/bench.sh" --fast "$@"
