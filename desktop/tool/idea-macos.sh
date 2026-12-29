#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Invoked from the IDEA Shell Script run configuration on macOS.
set -euo pipefail

exec "$(cd "$(dirname "$0")" && pwd)/run-macos.sh" "$@"
