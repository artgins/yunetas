#!/bin/bash
##############################################
#   Build check of the ESP32 port
#
#   ./check.sh [chip...]      default: esp32 esp32c3
#
#   Needs the environment of ESP-IDF 6.1, for example:
#       . ~/.espressif/tools/activate_idf_v6.1.1.sh
##############################################
cd "$(dirname "$0")" || exit 1

if [ -z "$IDF_PATH" ]; then
    echo "IDF_PATH is not set: activate the environment of ESP-IDF first"
    exit 1
fi

export YUNETAS_BASE="${YUNETAS_BASE:-$(cd ../../../.. && pwd)}"
export IDF_CCACHE_ENABLE=1

##############################################
#   Each chip builds its own copy of the project,
#   in build/<chip>/: ESP-IDF writes the drivers
#   it fetches inside the project
##############################################
check_chip() {
    local chip="$1"
    local dir="$PWD/build/$chip"
    local log="$dir/build.log"

    mkdir -p "$dir/project"
    cp -r CMakeLists.txt main partitions.csv sdkconfig.defaults* "$dir/project/"
    if python3 "$IDF_PATH/tools/idf.py" -C "$dir/project" -B "$dir/out" \
        -DSDKCONFIG="$dir/sdkconfig" -DIDF_TARGET="$chip" build > "$log" 2>&1
    then
        echo "$chip: OK, $(grep -a 'binary size' "$log" | tail -1)"
    else
        echo "$chip: FAILED, see $log"
        grep -aE "error:|undefined reference|CMake Error|overflow|is not a valid" "$log" | head -20
        return 1
    fi
}

chips=("$@")
if [ ${#chips[@]} -eq 0 ]; then
    chips=(esp32 esp32c3)
fi

pids=()
for chip in "${chips[@]}"; do
    check_chip "$chip" &
    pids+=($!)
done

result=0
for pid in "${pids[@]}"; do
    wait "$pid" || result=1
done
exit $result
