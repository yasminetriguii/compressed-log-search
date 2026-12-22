# compressed-log-search

A C++17 storage engine that compresses system logs and answers exact substring queries without unpacking the whole archive.

**Status:** in development.

## Objective

Operations teams keep logs for incident response, yet the two common storage choices are both expensive. Full-text indexes answer quickly but can take as much space as the logs themselves. General-purpose compression is cheap to store but every search must unpack everything.

This project builds a third option from first principles: a columnar, log-aware container whose metadata is rich enough to skip almost all of the data for a selective query.

## Planned milestones

1. Byte primitives and an LZ77 + Huffman codec
2. Log parser that separates static templates from variable tokens
3. Typed column encodings and a per-block shared dictionary
4. Block-skipping indexes: Bloom filter, xor filter, inverted index, n-gram filter
5. Archive container, query planner and command-line tool
6. Property-based tests, damage tests and benchmarks on public log data
