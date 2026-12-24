# compressed-log-search

`logarc` is a C++17 storage engine that compresses system logs and answers exact substring queries without unpacking the whole archive.

On a 14.6 MB Hadoop log it produces an archive **28.5x smaller** than the text, index included (`xz -9e`: 18.2x, with no index). On a 111 MB synthetic log it finds an identifier in **9.4 ms**, against 442 ms to unpack and scan. Results are identical to `grep` on 2,000 random queries.

[Technical report (PDF)](docs/technical-report.pdf) · [Architecture](docs/ARCHITECTURE.md) · [Results](docs/RESULTS.md) · [Development log](DEVELOPMENT_LOG.md) · [Screenshots](docs/screenshots/README.md) · [Data](docs/DATA.md)

![logarc search in Code::Blocks with its query plan](docs/screenshots/12_search_query_plan.jpg)

## The problem

Teams keep logs so they can investigate incidents, and both usual ways of storing them are expensive. Full-text indexes answer quickly, but the authors of [CLP](https://www.usenix.org/conference/osdi21/presentation/rodrigues) note that the index is of the same order of magnitude as the raw logs. General-purpose compression is cheap to store, but every search unpacks everything.

The cost is real. [Uber reported](https://www.uber.com/blog/reducing-logging-cost-by-two-orders-of-magnitude-using-clp) that keeping one month of uncompressed logs from its data platform would have cost 1.8 million dollars a year.

## How it works

Log lines come from a small number of print statements. `logarc` splits each line into its fixed template and its variables, stores each variable position as a typed column, and compresses the columns with its own LZ77 and Huffman coder. A search first asks which templates could contain the text, then which blocks could contain the identifier, and only then decompresses anything.

![Query plan](docs/figures/query_plan.png)

| Component | What was built |
| --- | --- |
| Compression | LZ77 with hash chains, length-limited canonical Huffman coding |
| Data layout | Five column encodings chosen by trial, dictionary shared across columns |
| Indexing | Bloom filter, xor filter, inverted index and 6-gram filter behind one interface |
| Query planning | Automaton over templates with per-slot character statistics |
| Reliability | CRC-32 on every segment, bounds-checked decoding, typed errors |

There are no third-party dependencies.

## Results

![Compression ratios](docs/figures/compression_ratio.png)

![Search time as the log grows](docs/figures/search_scaling.png)

Measured in Code::Blocks with GCC 8.1 on 64-bit Windows. Method, full tables and the index comparison are in [docs/RESULTS.md](docs/RESULTS.md).

## Build and run

### Code::Blocks

1. Open `logarc.cbp` in Code::Blocks 20.03 or later with a GCC toolchain that supports C++17.
2. Choose a target from the toolbar and press F9.

| Target | Purpose |
| --- | --- |
| `logarc` | Command-line tool. Set arguments under Project, Set programs' arguments. |
| `tests` | Release build of the test suite |
| `tests-debug` | Tests with checked standard library containers |
| `prepare-data` | Downloads and rebuilds the HDFS log sample |
| `bench` | Runs every experiment and writes CSV files to `results/` |

### Command line

```sh
g++ -std=c++17 -O2 -Iinclude src/*.cpp apps/logarc_main.cpp -o logarc
g++ -std=c++17 -O2 -Iinclude src/*.cpp tests/test_main.cpp -o logarc_tests
```

### Usage

```sh
logarc compress app.log app.larc
logarc search   app.larc "blk_668369363770234196" --word --line-number --explain
logarc search   app.larc "timeout" --count
logarc extract  app.larc restored.log
logarc verify   app.larc
```

`--word` states that the query is a complete token, which lets the default index skip blocks. To make fragments fast as well, compress with `--index gram-xor`.

## Repository layout

```
include/logarc/   public headers
src/              library
apps/             command-line tool, dataset preparation
tests/            test suite (no framework needed)
bench/            benchmark driver
scripts/          project generator, plots, grep comparison
results/          raw measurements
docs/             report, architecture, results, data, figures, screenshots
```

## Milestones

1. Byte primitives and codec
2. Parser and typed columns
3. Block indexes and template matcher
4. Container, search planner and command-line tool
5. Tests and Code::Blocks project
6. Benchmarks, two performance fixes and documentation

The [development log](DEVELOPMENT_LOG.md) records what went wrong along the way and how it was fixed.

## Limitations

- Variables without digits, such as user names, create one template per value. Logs dominated by them compress less well.
- Files of a few thousand lines do not repeat enough. `xz -9e` beat `logarc` on five of eight 2,000-line samples.
- The default index cannot skip blocks for partial identifiers.
- Ingestion is single-threaded, at 14 to 23 MB/s on the test machine.
- Archives are written once. Appending would mean adding blocks and a new footer.

## Next steps

Parallel ingestion by block, range predicates on numeric columns such as latency, and matching directly on encoded columns to avoid rebuilding candidate lines.

## References

1. K. Rodrigues, Y. Luo, D. Yuan. [CLP: Efficient and Scalable Search on Compressed Text Logs](https://www.usenix.org/conference/osdi21/presentation/rodrigues). OSDI 2021.
2. J. Wei et al. [LogGrep: Fast and Cheap Cloud Log Storage by Exploiting both Static and Runtime Patterns](https://doi.org/10.1145/3552326.3567484). EuroSys 2023.
3. T. M. Graf, D. Lemire. [Xor Filters: Faster and Smaller Than Bloom and Cuckoo Filters](https://doi.org/10.1145/3376122). ACM JEA, 2020.
4. J. Zhu et al. [Loghub: A Large Collection of System Log Datasets for AI-driven Log Analytics](https://arxiv.org/abs/2008.06448). ISSRE 2023.
