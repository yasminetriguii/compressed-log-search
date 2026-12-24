# Data

## HDFS log sample

The benchmark uses 104,815 consecutive lines logged by a Hadoop Distributed File System cluster on 9 November 2008, between 20:35:18 and 21:01:26. The lines are the start of the HDFS_v1 trace, first studied by Xu et al. (SOSP 2009) and distributed through the Loghub collection.

| | |
| --- | --- |
| File used | [HDFS_100k.log_structured.csv](https://raw.githubusercontent.com/logpai/loglizer/master/data/HDFS/HDFS_100k.log_structured.csv), from the [loglizer](https://github.com/logpai/loglizer) repository |
| Full trace | [Loghub on Zenodo](https://zenodo.org/records/8196385), 11,175,629 lines |
| Collection | [logpai/loghub](https://github.com/logpai/loghub) |
| Terms | Loghub data is free for research or academic work, with reference to the Loghub repository and paper. The data is downloaded, not redistributed here. |

### Fields in the source CSV

| Column | Meaning | Used |
| --- | --- | --- |
| LineId | Row number | no |
| Date, Time | `yymmdd` and `hhmmss` | yes |
| Pid | Thread or process id | yes |
| Level | `INFO` (104,814 lines) or `WARN` (1 line) | yes |
| Component | Emitting class, for example `dfs.DataNode$PacketResponder` | yes |
| Content | Free-text message | yes |
| EventId, EventTemplate | Labels from the publishers' own parser | no |

### Preparation

The `prepare-data` target rebuilds each raw line as `Date Time Pid Level Component: Content`, the format of the original log. It reads quoted CSV fields correctly and reports malformed records; there were none. The result is 14,612,398 bytes and holds 7,940 distinct block identifiers.

The publishers' templates are deliberately ignored. The archive finds its own templates, because a storage engine cannot rely on labels being available.

### Why this dataset

It has the property that makes log search hard: a few message formats carrying many high-cardinality identifiers. A typical incident query asks for every line that mentions one block, and those lines are scattered across components.

## Loghub 2,000-line samples

Eight samples (HDFS, BGL, OpenSSH, Apache, Linux, Zookeeper, Thunderbird, Spark) from [logpai/loghub](https://github.com/logpai/loghub) check that the parser and encoders work on other formats. Results are in [`results/loghub_2k.csv`](../results/loghub_2k.csv).

## Synthetic service log

`src/workload.cpp` generates interleaved requests crossing eight services, with a request id repeated on several lines, skewed service popularity and heavy-tailed latencies. It exists to test scaling at sizes the real sample does not reach. The seed is fixed, so every run produces the same bytes. Results on this data are always labelled synthetic.
