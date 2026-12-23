#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Compare identical, offline UI scenes. The reference device is Pear's
# selected Vulkan GPU. CUDA runs only the pixel comparisons.
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build}
out=$(mktemp -d "$build/glass-check.XXXXXXXX")
echo "Snapshots in $out"
nvcc -O3 -arch=native tools/glass_compare.cu -lpng -o "$build/glass-compare"
export PEAR_SNAPSHOT_MOJAVE=1
for view in top tools; do
    if [[ $view == tools ]]; then export PEAR_SNAPSHOT_SCRIPTS=1; fi
    for scale in 1 2; do
        args=(--snapshot --offline "--$view")
        if [[ $scale == 2 ]]; then args+=(--scale 2); fi
        for recipe in {0..5}; do
            export PEAR_SNAPSHOT_RECIPE=$recipe
            stem="$out/$view-${scale}x-$recipe"
            echo "$view ${scale}x recipe $recipe"
            "$build/pear-native" "${args[@]}" >"$stem-gpu.png"
            VK_DRIVER_FILES=/nonexistent "$build/pear-native" "${args[@]}" --legacy >"$stem-cpu.png"
            "$build/glass-compare" "$stem-gpu.png" "$stem-cpu.png"
        done
    done
done
