#!/usr/bin/env bash
set -euo pipefail

action=${1:-build}
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
project=$root/firmware/esp_mosaico
build=$root/artifacts/mosaico/build
case "$action" in
    configure) args=(set-target esp32s31) ;;
    build|reconfigure) args=("$action") ;;
    *) echo "Usage: $0 [configure|build|reconfigure]" >&2; exit 2 ;;
esac

: "${IDF_PATH:?Activate the intended ESP-IDF environment first}"
: "${IDF_PYTHON_ENV_PATH:?Activate the matching ESP-IDF Python environment first}"
idf=$IDF_PATH/tools/idf.py
python=$IDF_PYTHON_ENV_PATH/bin/python
if [[ ! -f "$idf" || ! -x "$python" ]]; then
    echo "Invalid SDK or Python path: $idf / $python" >&2
    exit 2
fi
if [[ -n "${VIRTUAL_ENV:-}" && ! "$VIRTUAL_ENV" -ef "$IDF_PYTHON_ENV_PATH" ]]; then
    echo "VIRTUAL_ENV conflicts with IDF_PYTHON_ENV_PATH; activate only the intended SDK." >&2
    exit 2
fi

# The bootloader occupies one of the two outer Ninja slots.
export IDF_PY_BUILD_JOBS=2 CMAKE_BUILD_PARALLEL_LEVEL=1
export PYTHONUNBUFFERED=1 PYTHONUTF8=1
targets=$("$python" "$idf" --list-targets)
preview=()
if ! grep -qx esp32s31 <<< "$targets"; then
    targets=$("$python" "$idf" --preview --list-targets)
    grep -qx esp32s31 <<< "$targets" || { echo "Selected SDK does not support esp32s31." >&2; exit 2; }
    preview=(--preview)
fi

if [[ "$action" != configure && -f "$build/project_description.json" ]]; then
    # Check the SDK of an existing Ninja graph before idf.py can reuse it.
    "$python" -c 'import json, os, sys
with open(sys.argv[1], encoding="utf-8") as f:
    cached = os.path.realpath(json.load(f)["idf_path"])
active = os.path.realpath(os.environ["IDF_PATH"])
if cached != active:
    sys.exit(f"Build directory uses {cached}, not {active}; run configure.")' "$build/project_description.json"
fi

# Keep generated Kconfig in this worktree's private build tree.
exec "$python" "$idf" ${preview[@]+"${preview[@]}"} -C "$project" -B "$build" \
    -DSDKCONFIG="$build/sdkconfig" -DSDKCONFIG_DEFAULTS="$project/sdkconfig.defaults" "${args[@]}"
