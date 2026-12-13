#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s build/compile_commands.json || { echo "Configure CMake in build/ first" >&2; exit 1; }
clang-tidy --verify-config
find src tests -type f \( -name '*.cpp' -o -name '*.h' \) -print0 |
    xargs -0 clang-format --dry-run --Werror
find src tests -name '*.cpp' -print0 |
    xargs -0 -P "${JOBS:-3}" -n1 clang-tidy -p build --quiet --warnings-as-errors='*'
