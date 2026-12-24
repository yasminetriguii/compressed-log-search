# Architecture

![Write path and archive layout](figures/architecture.png)

## Modules

| Module | Responsibility | Depends on |
| --- | --- | --- |
| [`bytes`](../include/logarc/bytes.hpp) | Varints, bounds-checked reader, CRC-32, hashing, error type | none |
| [`lzh`](../include/logarc/lzh.hpp) | LZ77 matching and canonical Huffman coding | bytes |
| [`line_parser`](../include/logarc/line_parser.hpp) | Splits lines into template and variables, keeps per-slot statistics | none |
| [`column_codec`](../include/logarc/column_codec.hpp) | Typed column encodings and the shared dictionary | bytes, lzh |
| [`block_index`](../include/logarc/block_index.hpp) | Bloom, xor, inverted and 6-gram indexes | bytes, line_parser |
| [`template_matcher`](../include/logarc/template_matcher.hpp) | Decides whether a template can produce a query | line_parser |
| [`archive`](../include/logarc/archive.hpp) | Container format, ingestion, search, extraction | all of the above |

## File format

```
header    magic, version, index kind                      6 bytes
block 0   row map | column segments | shared values | filter
block 1   ...
postings  inverted index only
footer    templates, slot statistics, block directory     compressed
trailer   footer offset, size, CRC-32, magic             20 bytes
```

Every segment has its own CRC-32 in the directory. A reader opens a file by reading the trailer, then the footer, then only the segments a query needs. The layout suits object storage, where each segment would be one range request.

## Decisions and trade-offs

### A token with a digit is a variable

The parser makes one pass and needs no training. Its known weakness is a variable made only of letters, such as a user name, which creates a separate template per value. Similarity-based parsers such as Drain handle that case at the cost of a threshold and order-dependent results. The simple rule also gives the search stage a guarantee it depends on: any token containing a digit was stored as a variable, so the index can prove its absence.

### Columns are grouped by template

Values from one position of one message format resemble each other, which suits both compression and skipping. The cost is that lines must be put back in order, so each block stores a row map (3.9% of the HDFS archive).

### Encodings are chosen by measurement

For each column the encoder writes a sample of up to 1,024 values with every applicable encoding, compresses each result and keeps the smallest. Statistics-based rules would be faster, but would also have to predict how a later LZ77 stage reacts. If a chosen encoding fails on a value outside the sample, the next best is used.

### A dictionary shared across columns

Grouping by template separates repeated uses of one identifier, because the same block id appears in several message formats. Each block therefore stores identifiers that recur once, and columns refer to them. On HDFS this raises the ratio from 24.0x to 31.9x.

### Xor filter by default, others selectable

| Index | Finds whole tokens | Finds fragments | Size on HDFS, 4,096-line blocks |
| --- | --- | --- | --- |
| Bloom, 10 bits per key | yes | no | 83 KB |
| Xor, 8-bit fingerprints | yes | no | 83 KB |
| Inverted | yes, almost exactly | no | 235 KB |
| 6-gram xor | yes | yes | 439 KB |

At equal size the xor filter has half the false positive rate of the Bloom filter in theory (0.39% against 0.82%). It is immutable, which is acceptable because blocks never change. When fragment queries matter, `--index gram-xor` trades archive size for them.

### Filters cannot change an answer

An index may only say "this block cannot match". Every surviving line is rebuilt and compared as text. The tests compare results with a plain scan for every index kind.

## Search

![Query plan for one identifier](figures/query_plan.png)

1. **Templates.** A nondeterministic automaton tracks how many query characters could have matched so far. Static characters advance one state. A variable slot can absorb characters it has held before, up to its longest recorded value. The verdict is never, always or maybe.
2. **Directory.** Blocks that contain none of the possible templates are dropped. A count over templates marked "always" is answered from the directory without touching the data.
3. **Index.** Blocks whose filter excludes a required token are dropped.
4. **Decode.** Only the candidate templates' segments are decompressed.
5. **Verify and order.** Rebuilt lines are compared with the query, then placed in original order using the row map.

## Complexity

Let *n* be input bytes, *t* the total template length, *q* the query length, *B* the number of blocks and *b* the bytes in one block.

| Operation | Time | Memory |
| --- | --- | --- |
| Ingestion | O(n) expected; match search is capped at 24 candidates per position | one block, the template dictionary, inverted postings if chosen |
| Template matching | O(tq) for static text, O(q²) per variable slot | O(q) |
| Filter probe | O(1) per key and block | filters stay loaded after first use |
| Search | O(tq + tq² worst case + B + b x surviving blocks) | the largest surviving block |

## Memory management and errors

All buffers are owned by standard containers and resources close through destructors; nothing is freed by hand. Column values are stored back to back in one arena with an offset array, which avoids one allocation per string.

Archives are treated as untrusted input. Reads are bounds-checked, counts are limited by the bytes that could back them, and Huffman tables are validated before use. Failures raise `logarc::Error` with a category that the command-line tool maps to an exit code.
