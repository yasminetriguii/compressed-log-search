#!/bin/sh
# Downloads the public HDFS log sample and rebuilds the raw log lines.
# Build the "prepare-data" target first. Run from the repository root.
set -e
mkdir -p data
curl -L --fail -o data/HDFS_100k.log_structured.csv https://raw.githubusercontent.com/logpai/loglizer/master/data/HDFS/HDFS_100k.log_structured.csv
bin/Release/prepare_hdfs data/HDFS_100k.log_structured.csv data/HDFS_100k.log
