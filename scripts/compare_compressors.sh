#!/bin/sh
# Sizes of general-purpose compressors on the benchmark inputs, for reference.
# usage: compare_compressors.sh NAME=FILE... > results/external_compressors.csv
echo "dataset,compressor,bytes,ratio"
for pair in "$@"; do
    name=${pair%%=*}; file=${pair#*=}
    raw=$(wc -c < "$file")
    for tool in "gzip -6" "gzip -9" "zstd -q -3" "zstd -q -19" "xz -6" "xz -9e"; do
        size=$($tool -c "$file" | wc -c)
        awk -v n="$name" -v t="$tool" -v s="$size" -v r="$raw" 'BEGIN { sub(/ -q/, "", t); printf "%s,%s,%d,%.3f\n", n, t, s, r / s }'
    done
done
