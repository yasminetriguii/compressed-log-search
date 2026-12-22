@echo off
rem Downloads the public HDFS log sample and rebuilds the raw log lines.
rem Build the "prepare-data" target first. Run from the repository root.
setlocal
if not exist data mkdir data
curl -L --fail -o data\HDFS_100k.log_structured.csv https://raw.githubusercontent.com/logpai/loglizer/master/data/HDFS/HDFS_100k.log_structured.csv || exit /b 1
bin\Release\prepare_hdfs.exe data\HDFS_100k.log_structured.csv data\HDFS_100k.log
