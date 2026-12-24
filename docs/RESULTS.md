# Results

Timings come from the Code::Blocks release build (GCC 8.1, `-O2`, 64-bit Windows) on a shared university virtual desktop. Files were in the operating system cache, so timings measure CPU work and not disk latency. Archive sizes and pruning percentages are deterministic and matched a separate GCC 13.3 build on Linux exactly.

Raw numbers: [`results/windows-gcc8`](../results/windows-gcc8) (transcribed from the console output in screenshots 07 to 09), [`results/linux-gcc13`](../results/linux-gcc13) (CSV written by the benchmark), [`results/external_compressors.csv`](../results/external_compressors.csv).

## Compression

![Compression ratios](figures/compression_ratio.png)

The same LZ77 and Huffman coder reaches 11.6x on plain HDFS text, level with `gzip -9`. The gain to 31.9x comes from the layout alone. With the default index included, the HDFS archive is 28.5x smaller than the text, against 18.2x for `xz -9e`.

The method pays off only once templates repeat often. On eight 2,000-line Loghub samples `logarc` beat `gzip -9` on seven, and beat `xz -9e` on three (HDFS, Apache and Spark).

| Sample | Templates | logarc | gzip -9 | xz -9e |
| --- | ---: | ---: | ---: | ---: |
| HDFS | 20 | 7.4x | 5.3x | 6.8x |
| BGL | 187 | 5.9x | 5.6x | 8.1x |
| OpenSSH | 184 | 18.0x | 14.5x | 23.1x |
| Apache | 13 | 29.5x | 18.6x | 25.4x |
| Linux | 176 | 14.7x | 14.8x | 21.6x |
| Zookeeper | 60 | 15.8x | 13.8x | 18.8x |
| Thunderbird | 206 | 11.1x | 9.4x | 16.5x |
| Spark | 38 | 26.9x | 15.1x | 21.6x |

## Search time as the log grows

![Search scaling](figures/search_scaling.png)

A lookup opens about one block however large the log is. At 111 MB it takes 9.4 ms, against 442 ms to unpack and scan the same codec's output and 94 ms to scan uncompressed text already in memory. Below roughly 11 MB the plain scan is faster.

## Index comparison

![Index trade-offs](figures/index_tradeoffs.png)

| Index | Ratio | Present, ms | Absent, ms | Fragment, ms |
| --- | ---: | ---: | ---: | ---: |
| none | 26.9x | 49.4 | 48.8 | 53.3 |
| token-bloom | 23.3x | 4.0 | 0.08 | 53.8 |
| token-xor | 23.3x | 4.0 | 0.07 | 53.6 |
| token-inverted | 18.8x | 3.9 | 0.07 | 53.8 |
| gram-xor | 14.9x | 4.0 | 0.08 | 4.3 |

HDFS, 4,096 lines per block, median of 60 queries per class. The three token indexes tie on lookup time because decoding the matching block dominates; they differ in size. Only the 6-gram index helps with fragments, and it costs 36% of the ratio relative to the token filters.

## Block size

![Block size](figures/block_size.png)

Larger blocks compress better until about 32,768 lines and make each hit more expensive. The default of 16,384 gives up 5% of the best ratio for a third less time per lookup.

## Effect of two fixes

| Change | Before | After |
| --- | ---: | ---: |
| Slot statistics: share of lines rebuilt to count `PacketResponder` | 55.25% | 0% |
| Slot statistics: archive bytes read for the same query | 404,348 | 0 |
| Shared dictionary grouping: synthetic log ratio | 5.54x | 9.41x |
| Shared dictionary grouping: HDFS ratio, 16,384-line blocks | 32.01x | 31.94x |
| Shared dictionary grouping: HDFS ratio, 4,096-line blocks | 28.79x | 26.90x |

The second fix has a cost on HDFS with small blocks, discussed in the [development log](../DEVELOPMENT_LOG.md).

## Correctness

| Check | Result |
| --- | --- |
| Release tests, Windows, GCC 8.1 | 19 of 19 cases, 99,779 checks |
| Address and undefined behaviour sanitizers, Linux, GCC 13.3 | 19 of 19 cases, no reports ([log](../results/logs/tests_address_ub_sanitizer.txt)) |
| Random substrings compared with `grep`, all five index kinds, four real logs | 2,000 of 2,000 queries identical ([log](../results/logs/grep_equivalence.txt)) |
