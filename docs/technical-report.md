---
title: "Exact Search over Compressed System Logs"
subtitle: "Design, implementation and evaluation of the logarc storage engine"
author: "Yasmine Trigui"
date: "21 December 2026"
geometry: margin=1in
fontsize: 11pt
colorlinks: true
urlcolor: blue
linkcolor: black
toc: true
toc-depth: 1
numbersections: true
---

\newpage

# Executive summary

System logs are kept for the rare moment when somebody needs one line out of millions. Storing them for that moment is costly either way: a full-text index makes the line easy to find but takes much of the space the logs did, while general-purpose compression saves the space but forces every search to unpack everything.

This report describes `logarc`, a C++17 storage engine that compresses logs by their structure and uses the same structure to avoid work at query time. The codec, column encodings, filters, file format and query planner are all implemented in the project, with no third-party libraries.

On a 14.6 MB log from a Hadoop cluster, the archive is 28.5 times smaller than the text with its index included. The strongest general-purpose setting tested, `xz -9e`, reaches 18.2 times without any index. On a 111 MB synthetic service log, finding an identifier takes 9.4 ms at the median, compared with 442 ms to unpack and scan. Lookup time stayed between 9.2 and 9.4 ms while the log grew sixteenfold. Search results were identical to `grep` for 2,000 random queries over four real logs.

The approach has limits. Very small files gain little, variables without digits are handled poorly, and the default index does not speed up searches for part of an identifier. An optional index does, at a measured cost of about a third of the compression ratio.

Source code: <https://github.com/yasminetriguii/compressed-log-search>

# Problem

## What operators face

Rodrigues et al. [1] observe that widely used log search tools build indexes whose size is within the same order of magnitude as the raw logs. Uber's engineers gave a concrete price [2]: three days of uncompressed logs from one data platform cost 180,000 dollars a year to store, and one month would have cost 1.8 million. Their earlier response had been to discard logs quickly, which defeats the purpose of keeping them.

## Concept

Two observations suggest a middle path. First, log text is produced by a small set of print statements, so most characters are predictable once the statement is known. Second, most searches during an incident are selective: one request id, one host, one error message. An engine that knows which statements and which values each block contains can rule out nearly all of the data before decompressing it.

The project tests that idea by building the complete path, from raw text to exact search results, and measuring each part separately.

## Requirements

- **Lossless.** Any input, including binary data and unusual line endings, must be restored byte for byte.
- **Exact.** Search returns the lines a scan of the original text would return. Indexes may affect speed only.
- **Selective.** The work done for a query should depend on how many blocks can match, not on archive size.
- **Robust.** A damaged archive must produce an error, never a crash or a silent wrong answer.

# Existing approaches

**Inverted indexes** map each term to its locations. They answer term queries precisely and are the basis of general search engines [3], but log identifiers are mostly unique, so the dictionary itself becomes large.

**General-purpose compressors** combine dictionary matching [4] with entropy coding [5]. They see a stream of bytes and cannot use the fact that the third field of one message is always a block identifier.

**Log-specific systems** separate static text from variables. CLP [1] searches compressed logs through dictionaries of message types and variables, without a block index. LogGrep [6] also derives patterns inside variable values and stamps each stored unit with a summary of its contents. COPR [7] addresses the index alone and reports up to 93% less storage than an inverted index by accepting some false positives.

`logarc` draws on these ideas and differs in emphasis. It chooses column encodings by trial compression, keeps a dictionary shared across message types within a block, and puts four index structures behind one interface so that they can be compared on equal terms.

# Data

## Hadoop log

The main dataset is 104,815 consecutive lines from a Hadoop Distributed File System cluster, recorded on 9 November 2008 between 20:35:18 and 21:01:26. It is the beginning of the trace studied by Xu et al. [8], distributed through Loghub [9] and, in this excerpt, through the [loglizer](https://github.com/logpai/loglizer) project [10]. It contains 7,940 distinct block identifiers spread over a few dozen message formats, which makes it a good test of high-cardinality search.

The excerpt is published as a CSV file. The `prepare-data` target rebuilds each original line from its fields (Figure 1). No records were malformed. The result is 14,612,398 bytes. The template labels in the CSV are ignored, because a storage engine must find structure without help.

![Dataset preparation in Code::Blocks.](screenshots/06_dataset_preparation.jpg){width=88%}

## Synthetic log

Scaling needs more data than the excerpt provides. A generator produces interleaved requests across eight services, with each request id repeated on several lines and heavy-tailed latencies. It uses a fixed seed. Results on this data are labelled synthetic throughout and should not be read as performance on production logs.

## Other formats

Eight 2,000-line Loghub samples check that nothing is specific to Hadoop.

# Technical foundations

## Entropy coding with bounded code length

A Huffman code assigns symbol $i$ a length $\ell_i$ that satisfies the Kraft inequality,
$$\sum_i 2^{-\ell_i} \le 1 .$$
Limiting every length to $L = 13$ lets the decoder resolve any symbol with one lookup in a table of $2^{13}$ entries. When the optimal tree is deeper, lengths are clamped to $L$, which can push the sum above 1. Lengthening a code from $\ell$ to $\ell+1$ lowers the sum by $2^{-(\ell+1)}$. The implementation repeatedly lengthens the deepest code that is still below the limit until the inequality holds.

## Membership filters

A Bloom filter [11] with $m/n$ bits per key and $k$ hash functions has a false positive rate of about
$$\varepsilon \approx \left(1 - e^{-kn/m}\right)^k ,$$
which gives 0.82% for the 10 bits and 7 probes used here. An xor filter [12] stores an 8-bit fingerprint $f(x)$ so that
$$B[h_0(x)] \oplus B[h_1(x)] \oplus B[h_2(x)] = f(x)$$
for every key. It uses about 1.23 slots per key, or 9.84 bits, and its false positive rate is $2^{-8} \approx 0.39\%$. Construction peels a random three-part hypergraph: a slot touched by one remaining key fixes that key, and removing it may expose others.

## Matching a query against a template

A template is a sequence of characters and variable slots. Let $S$ be the set of $j$ such that the first $j$ query characters could have been matched by the text so far, with $0 \in S$ always. A static character $c$ moves $j$ to $j+1$ when $q_{j+1} = c$. A slot moves $j$ to every $j' > j$ for which $q_{j+1} \dots q_{j'}$ uses only characters the slot has held and is no longer than its longest value. If $|q| \in S$ at any point, the template might match. If the state set never reaches $|q|$, no value of the variables can produce the query, and the template is excluded with certainty.

# System architecture

![Write path and archive layout.](figures/architecture.png)

The library has seven modules with one-way dependencies, described in the [architecture document](https://github.com/yasminetriguii/compressed-log-search/blob/main/docs/ARCHITECTURE.md). Input is processed in blocks of 16,384 lines. Within a block, lines are grouped by template, and each variable position becomes a column. A row map records which template each line used so that order can be restored.

The footer holds the templates, slot statistics and a directory with the offset, size and checksum of every segment. Opening an archive reads the trailer and footer only.

![Query plan for one block identifier in the HDFS archive.](figures/query_plan.png)

# Implementation

## Parsing

A token is a maximal run of letters, digits, underscore, hyphen or period. A token that contains a digit is a variable. One byte value marks variables inside templates. Lines may legally contain that byte, so the parser treats it as variable text, which keeps static text free of it and the mapping reversible.

## Column encodings

| Encoding | Applies when | Example |
|:--|:-----|:----|
| Constant | every value is equal | a fixed port |
| Local dictionary | at most half the values are distinct | host names |
| Numeric | common prefix and a canonical integer | `blk_-1608999687919862906` |
| Composite | common shape with digit runs | `10.250.19.102` |
| Shared reference | value recurs across columns | block and request ids |
| Plain | always | anything else |

Numeric encoding accepts a value only when printing the parsed number reproduces it exactly, so leading zeros, `-0` and overflow fall through to another encoding. Integer vectors are written as plain varints, delta varints or fixed-width bytes, again chosen by trial.

![The template matcher in Code::Blocks.](screenshots/03_template_matcher_source.jpg){width=88%}

## Error handling

Archives are treated as untrusted. Reads are bounds-checked, element counts are limited by the bytes that could back them, and Huffman tables are validated before decoding. Failures carry a category that the command-line tool turns into an exit code.

# Development method

The library was written and profiled with GCC 13.3 on Linux, using address and undefined behaviour sanitizers, and then built, tested and benchmarked in Code::Blocks 20.03 with GCC 8.1 on Windows. Measurement drove two of the larger changes.

**Slot statistics.** Counting lines that contain `PacketResponder` originally rebuilt 57,913 of 104,815 lines, because the planner assumed a purely numeric slot might hold letters. Recording the characters each slot has held reduced the work to zero lines and zero data bytes.

**Shared dictionary grouping.** The first benchmark showed no benefit from the shared dictionary on synthetic logs. Hexadecimal ids were being scattered over many groups by their leading letters. Grouping by the text before the first separator raised the ratio from 5.54 to 9.41. It also lowered the HDFS ratio slightly at the default block size (32.01 to 31.94) and by 7% with 4,096-line blocks. That cost was accepted and is documented.

The full sequence, including a benchmark that had to be redesigned and an unfair comparison that was corrected, is in the [development log](https://github.com/yasminetriguii/compressed-log-search/blob/main/DEVELOPMENT_LOG.md).

# Testing

The central test is a property: for any text, query and index, search must equal a line-by-line scan. It is checked on generated logs and on random text over a small alphabet chosen to provoke boundary cases. Further cases cover round trips of binary data, damaged and truncated archives, Huffman length limiting, and filter error rates against theory.

![Release tests in Code::Blocks.](screenshots/05_release_tests.jpg){width=88%}

| Check | Result |
|:----|:----|
| Release tests, Windows, GCC 8.1 | 19 of 19 cases, 99,779 checks |
| Sanitizer build, Linux, GCC 13.3 | 19 of 19 cases, no reports |
| Comparison with `grep`, five index kinds, four real logs | 2,000 of 2,000 queries identical |

# Results

Timings are from the Windows release build on a shared virtual desktop, with files in the operating system cache. They therefore measure processor work and exclude disk latency. Sizes and pruning percentages are deterministic and matched the Linux build exactly.

## Compression

![Compression ratios without an index.](figures/compression_ratio.png)

On plain text the codec matches `gzip -9` at 11.6. Everything above that comes from layout. Typed encodings and the shared dictionary contribute separately: 24.0 and 26.9 alone, 31.9 together. On the synthetic log, columns without a shared dictionary are no better than plain text, because separating message types also separates repeated uses of one request id.

Adding the default index brings the HDFS archive to 512,884 bytes, a ratio of 28.5.

![Compression and scaling output, start of the run.](screenshots/08_benchmark_compression.jpg){width=88%}

## Search

![Median lookup time as the synthetic log grows.](figures/search_scaling.png){width=85%}

The archive search opens about one block regardless of size. The baselines grow linearly. The scan of uncompressed text assumes the whole log is already in memory, which is the most favourable case for it, and it still falls behind above roughly 11 MB.

## Choice of index

![Index comparison on HDFS with 4,096-line blocks.](figures/index_tradeoffs.png)

The three token indexes give nearly equal lookup times, because decoding the matching block dominates. The inverted index removes false positives but takes almost three times the space. For identifier fragments only the 6-gram filter helps: 4.3 ms against about 54 ms. The xor filter was made the default because it is as small as the Bloom filter, has a lower theoretical error rate, and leaves most of the compression intact.

## Block size

![Effect of block size on HDFS.](figures/block_size.png)

Ratio improves up to 32,768 lines per block while lookup cost grows with every step. The default of 16,384 is 5% below the best ratio and takes a third less time per lookup than the next size.

# Performance evaluation

Ingestion ran at 23.4 MB/s on HDFS and 14.0 MB/s on the 111 MB synthetic log with its index, on one thread. Trial encoding is the main reason ingestion is slower than the bare codec, which packed plain text at 54.4 MB/s. Extraction ran at 174.9 MB/s on HDFS.

For a lookup, the cost is one block: decompressing its candidate columns, rebuilding candidate lines and comparing text. Rebuilding every candidate line is the clearest remaining inefficiency.

# Limitations

- Variables without digits produce one template per value. A log dominated by user names would inflate the template dictionary.
- Small inputs do not repeat enough. `xz -9e` compressed five of the eight 2,000-line samples better.
- The HDFS excerpt covers 26 minutes of one cluster. Results on other systems will differ.
- Scaling was measured on synthetic data only.
- The virtual desktop is shared, so individual timings vary between runs.
- The two published systems closest to this design, CLP and LogGrep, were not benchmarked here. No claim is made about relative performance.

# Future work

Blocks are independent, so ingestion could run in parallel. Numeric columns could store minimum and maximum values to support range conditions such as latency above a threshold. Comparing the query with encoded values would avoid rebuilding most candidate lines. Binary fuse filters [13] would reduce index size further. A comparison with CLP and LogGrep on the complete HDFS trace would place the results in context.

# References

[1] K. Rodrigues, Y. Luo, and D. Yuan, "CLP: Efficient and scalable search on compressed text logs," in *Proc. 15th USENIX Symp. Operating Systems Design and Implementation (OSDI)*, 2021, pp. 183-198. <https://www.usenix.org/conference/osdi21/presentation/rodrigues>

[2] D. Agrawal and J. Luo, "Reducing logging cost by two orders of magnitude using CLP," Uber Engineering Blog, Sep. 2022. <https://www.uber.com/blog/reducing-logging-cost-by-two-orders-of-magnitude-using-clp>

[3] J. Zobel and A. Moffat, "Inverted files for text search engines," *ACM Computing Surveys*, vol. 38, no. 2, 2006. <https://doi.org/10.1145/1132956.1132959>

[4] J. Ziv and A. Lempel, "A universal algorithm for sequential data compression," *IEEE Trans. Information Theory*, vol. 23, no. 3, pp. 337-343, 1977. <https://doi.org/10.1109/TIT.1977.1055714>

[5] D. A. Huffman, "A method for the construction of minimum-redundancy codes," *Proc. IRE*, vol. 40, no. 9, pp. 1098-1101, 1952. <https://doi.org/10.1109/JRPROC.1952.273898>

[6] J. Wei et al., "LogGrep: Fast and cheap cloud log storage by exploiting both static and runtime patterns," in *Proc. EuroSys*, 2023. <https://doi.org/10.1145/3552326.3567484>

[7] J. Reichinger, T. Krismayer, and J. Rellermeyer, "COPR: Efficient, large-scale log storage and retrieval," arXiv:2402.18355, 2024. <https://arxiv.org/abs/2402.18355>

[8] W. Xu, L. Huang, A. Fox, D. Patterson, and M. I. Jordan, "Detecting large-scale system problems by mining console logs," in *Proc. 22nd ACM Symp. Operating Systems Principles (SOSP)*, 2009, pp. 117-132. <https://doi.org/10.1145/1629575.1629587>

[9] J. Zhu, S. He, P. He, J. Liu, and M. R. Lyu, "Loghub: A large collection of system log datasets for AI-driven log analytics," in *Proc. IEEE Int. Symp. Software Reliability Engineering (ISSRE)*, 2023. <https://arxiv.org/abs/2008.06448>

[10] S. He, J. Zhu, P. He, and M. R. Lyu, "Experience report: System log analysis for anomaly detection," in *Proc. IEEE ISSRE*, 2016. <https://doi.org/10.1109/ISSRE.2016.21>

[11] B. H. Bloom, "Space/time trade-offs in hash coding with allowable errors," *Communications of the ACM*, vol. 13, no. 7, pp. 422-426, 1970. <https://doi.org/10.1145/362686.362692>

[12] T. M. Graf and D. Lemire, "Xor filters: Faster and smaller than Bloom and cuckoo filters," *ACM J. Experimental Algorithmics*, vol. 25, 2020. <https://doi.org/10.1145/3376122>

[13] T. M. Graf and D. Lemire, "Binary fuse filters: Fast and smaller than xor filters," *ACM J. Experimental Algorithmics*, 2022. <https://arxiv.org/abs/2201.01174>
