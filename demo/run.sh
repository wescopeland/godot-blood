#!/usr/bin/env bash
set -euo pipefail

export PATH="$PATH:$HOME/.blood/bin"
exec python3 "$(dirname "${BASH_SOURCE[0]}")/run.py" "$@"
