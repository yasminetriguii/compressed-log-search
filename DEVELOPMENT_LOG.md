# Development log

All work took place on 21 December 2026. The library was first written, sanitized and profiled with GCC 13.3 on Linux, then loaded into Code::Blocks 20.03 on Windows, where the release build, tests, dataset preparation, final benchmark and command-line runs recorded in [`docs/screenshots`](docs/screenshots) were done. Commits group the code by milestone; the tests and fixes described below preceded the first upload, so the history shows the finished modules and not each edit.

## 1. Choosing the problem

Two candidates were compared: indexing high-cardinality metrics, and searching compressed logs. Logs were chosen for three reasons. The cost problem is documented by operators, public traces exist, and the solution touches compression, indexing, storage layout and query planning together.

## 2. Codec

LZ77 with hash chains, one-step lazy matching and a "repeat last distance" symbol, followed by canonical Huffman codes capped at 13 bits. The cap keeps the decoder to a single table lookup. When the optimal tree is deeper, lengths are clamped and the Kraft sum is repaired by lengthening the deepest codes that still have room.

Check: on 14.6 MB of HDFS text the codec reaches 11.6x, the same as `gzip -9`.

## 3. Parser, columns and container

The first end-to-end version compressed the HDFS log 32.0x without an index, and its output matched `grep -nF` on four hand-picked queries.

## 4. Problem: queries for plain words rebuilt most of the log

Counting `PacketResponder` marked all 31 templates as possible and rebuilt 57,913 of 104,815 lines. The matcher assumed any variable could contain any token character, so even a slot that only ever held digits might have held `PacketResponder`.

**Fix.** The footer now records, for every slot, a 128-bit set of the characters seen and the longest value. The matcher consults both. The same query is answered from the footer alone: 6 possible templates, no lines rebuilt, no data segments read.

## 5. Tests

The suite centres on one property: for any text, any query and any index, search must return what a line-by-line scan returns. Inputs include generated service logs, random text over a small alphabet that provokes edge cases, and binary data containing the parser's own placeholder byte. Other cases cover damaged streams, truncated files and the length-limited Huffman path.

An early version could not detect damage to one header byte, the index kind, because no checksum covered it. The byte is now repeated in the checksummed footer and compared on open.

## 6. Problem: the first benchmark did not finish

It timed every query three times for 200 queries per class, including the baseline that rescans the whole archive each time. The run was stopped after ten minutes. Each class now has 60 queries timed once, and medians are reported.

## 7. Problem: the shared dictionary did nothing on synthetic logs

The first complete run showed 5.54x with and without the shared dictionary. Values were grouped by everything before their first digit, so hexadecimal ids such as `req-ab3f` and `req-7c01` fell into different groups and few groups qualified.

**Fix.** Group by the text before the first separator, and treat a bare run of hex letters as part of the id. The synthetic ratio rose to 9.41x.

**Side effect.** HDFS fell from 32.01x to 31.94x with 16,384-line blocks and from 28.79x to 26.90x with 4,096-line blocks. The cause was not isolated. The change was kept because request ids of this form are common in service logs.

Both runs are stored: [`results/iteration-1`](results/iteration-1) and [`results/linux-gcc13`](results/linux-gcc13).

## 8. Problem: the index comparison was unfair

Filters were read from disk for every query, while the inverted index stayed in memory after its first use. Filters are now kept as well, and each index is loaded before timing starts.

## 9. Code::Blocks on Windows

`logarc.cbp` built all five targets with GCC 8.1 without source changes to the library, and 19 of 19 release tests passed. Archive sizes and pruning figures matched Linux exactly.

The dataset was originally fetched by a batch script. The lab desktop does not permit the command prompt, so the script was removed and `prepare-data` now downloads the file itself through a Windows system library.

The debug build, which adds checked standard library containers, had passed 13 of 19 cases when it was last captured. The full suite passes under address and undefined behaviour sanitizers on Linux.

## 10. Final comparison

Default index choice: `token-xor`. It matches the Bloom filter's size and lookup time with fewer false positives in theory, and costs far less space than the inverted index. `gram-xor` stays available for fragment searches.

Checks added at the end: 2,000 random substrings compared with `grep` across four real logs, and eight additional log formats round-tripped. The latter showed that `xz -9e` still wins on five of eight very small files, which is recorded as a limitation.
