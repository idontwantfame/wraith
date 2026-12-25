#!/usr/bin/env bash
# analyse.sh: run clang-tidy (.clang-tidy) over the firmware's sources, compiled for
# the host against the test stand-ins, like the tests. From the repo root, after
# `pio test -e native` has fetched ArduinoJson:
#
#   tools/ci/analyse.sh [file.cpp...]
set -euo pipefail

JSON=.pio/libdeps/native/ArduinoJson/src
if [[ ! -d "$JSON" ]]; then
  echo "missing $JSON: run 'pio test -e native' first" >&2
  exit 1
fi
FLAGS=(-std=c++17 -Iinclude -Isrc -Itest/support -Itest/support/fake -isystem "$JSON"
       -DWRAITH_FW_BUILD=1)
if [[ "$(uname)" == Darwin ]]; then
  FLAGS+=(-isysroot "$(xcrun --show-sdk-path)")
fi
if [[ $# -eq 0 ]]; then set -- src/*.cpp; fi

# One process per file, a few at a time; any finding makes xargs, and this, fail.
printf '%s\0' "$@" | xargs -0 -P 4 -I{} clang-tidy --quiet {} -- "${FLAGS[@]}"
echo "clang-tidy: no findings in $# files"
