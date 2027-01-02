#!/usr/bin/env bash
# Runs src/reallm_test.lua, each test in a new throwaway REAPER with an empty project.
# Example: ./run-reaper-tests.sh build/windows/Debug/reaper_reallm-x64.dll --filter '<Lua pattern>'
# The other options are in common/reaper-tests/run-reaper-tests.sh.
set -euo pipefail

folder="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# The tests use ReaFir, which is a VST.
exec "$folder/common/reaper-tests/run-reaper-tests.sh" --script "$folder/src/reallm_test.lua" --each --jobs 4 --vst \
    --copy "$folder/src/reallm_test.jsfx" Effects "$@"
