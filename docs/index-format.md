# The inverted index

Osprey's lexical index is a set of immutable segments, one per shard, written by the C++ engine under `engine/src/osprey/index` and searched by the query engine under `engine/src/osprey/query`. This page describes what is on disk, how it is built, and how a query runs over it. Numbers come from benchmarks on one laptop and are described with each table.

## Fields

Each passage is indexed in two fields:

- `text`: the title, the section path and the body, in that order. Ranked retrieval scores this field alone, so every query term has a single BM25 score per document, which is what Block-Max WAND needs.
- `title`: the title alone. It serves `title:` restrictions and title-match features in later ranking stages.

Consecutive parts of the `text` field are separated by one unused position, so a phrase can never match across the end of a title and the start of a body.

The dictionary keys a term by one field byte (0 for `text`, 1 for `title`) followed by the analysed term, so each field's terms form one contiguous range.

## Segment files

A segment is a directory. A segment is complete when `meta.pb` exists, because `meta.pb` is written last.

| File | Contents |
| --- | --- |
| `meta.pb` | a `SegmentMeta` protobuf (`proto/osprey/v1/segment.proto`): format and analyzer versions, document count, per-field length totals for the segment and for the whole collection, the collection's statistics id and document count, the BM25 k1 and b used for block maxima, and the size and CRC32C of every other file |
| `terms.idx` | for each dictionary block: the block's first key (length-prefixed) and its offset in `terms.dict` (fixed64); then a fixed64 count of all keys |
| `terms.dict` | keys in bytewise order, in front-coded blocks of 32 |
| `postings.doc` | per key, its postings in blocks of 128 |
| `postings.pos` | per key, its positions, grouped by the same blocks |
| `norms` | one byte per document for `text`, then one per document for `title` |
| `stored` | titles and passage text in zstd frames of about 16 KiB |
| `docmap` | the global key (fixed64) of each local document id |

Integers are little-endian. Varints are LEB128: 7 bits per byte, low bits first, high bit set on every byte but the last.

A reader refuses a segment whose format or analyzer version differs from its own. It also refuses any file whose size or checksum disagrees with `meta.pb`; checksum verification can be turned off for trusted local files.

### Dictionary entries

Each dictionary entry holds:

```
varint shared-prefix length, varint suffix length, suffix bytes,
varint df, varint global df, varint collection frequency − df,
(first entry of a block only) varint postings offset, varint positions offset,
varint postings bytes, varint positions bytes, float32 maximum score
```

`df` counts documents in this segment, and the cursor uses it to know how many postings to read. The global df is the collection-wide count, and IDF uses it, so every shard scores a term identically. Lists lie end to end in key order, so an entry's offsets are the previous entry's offset plus its length.

A lookup binary-searches the block-first keys, which are kept in memory, then decodes at most 32 entries of one block.

### Postings

A list is a sequence of blocks of 128 postings, the last one possibly partial. Each block starts with a header:

```
varint last doc id − previous block's last doc id   (the first block stores its own)
varint payload bytes
varint positions bytes
byte   block maximum score, quantized
```

The header gives the payload length, so a cursor can step from header to header without decoding anything. Query evaluation uses this to read a block's maximum before deciding whether to decode the block.

The payload depends on the block:

- **Full block:** a width byte and 128 doc-id gaps minus one, bit-packed at that width; then a width byte and 128 frequencies minus one, bit-packed. Value i occupies bits [i × w, (i + 1) × w) of a little-endian bit stream. Consecutive documents with frequency 1 therefore cost no bits at all.
- **Last, partial block:** VByte gaps minus one, then VByte frequencies minus one.

Positions are VByte deltas within each document. The doc header records the length of each block's positions group, so blocks that are skipped never touch `postings.pos`.

#### Block maxima

A block's maximum score is stored in 8 bits as a fraction of the list's maximum score, which is kept in the dictionary as a float32. The value is rounded up: the stored bound is never below the block's true maximum, and is at most 1/255 of the list maximum above it. Rounding down could let Block-Max WAND skip a block that holds a top-k document.

Maxima are computed with the collection's statistics and the BM25 parameters recorded in `meta.pb`. Queries must score with the same parameters.

#### Choosing the codec

`engine/bench/postings_codec_benchmark.cc` compares four codecs on full blocks. The data is a synthetic collection: 200,000 passages in articles of 1 to 19 consecutive passages, drawn from a Zipf(1) vocabulary of 500,000 terms, which gives 16.6 million postings. Times are for decoding blocks that are already in the CPU cache, on one core of an Intel Core Ultra 9 185H.

| Codec | Doc ids: bits per posting | Doc ids: ns per posting | Frequencies: bits | Frequencies: ns |
| --- | --- | --- | --- | --- |
| VByte | 9.82 | 2.03 | 8.00 | 0.61 |
| Stream VByte (SSSE3) | 11.28 | 0.69 | 10.00 | 0.42 |
| Bit packing, blocks of 128 | 8.30 | 0.76 | 1.93 | 0.39 |
| Elias-Fano per block | 7.73 | 1.34 | | |

Bit packing is within 4% of the fastest decoder at less than half its size, and uses no SIMD instructions, so the same code runs in the WebAssembly build. Unpacking is generated for each of the 33 widths, with every bit offset a compile-time constant, which made it 1.7 times faster than a loop.

Blocks of 64, 128 and 256 cost 10.47, 10.23 and 9.94 bits per posting. 128 is the usual middle point between finer skipping and header overhead.

### Norms

BM25 needs each document's field length. The `norms` file stores it in one byte:

- lengths 0 to 127 exactly;
- longer lengths in 16 steps per doubling, rounded down;
- 31,744 tokens and above all share the top value.

Passages average about 100 tokens, so nearly every passage and every title is stored exactly. On modelled passage lengths, the mean change to a BM25 score is 0.07%, against 0.28% for Lucene's SmallFloat byte. Because the length factor has only 256 possible values, scoring precomputes all of them, and scoring a posting is one table lookup, an add, a multiply and a divide.

### Stored text

Documents are packed, in doc-id order, into blocks of about 16 KiB. Each document is stored as a length-prefixed title and a length-prefixed body.

Each block is one zstd frame at level 3 with zstd's content checksum. After the blocks come an index of (offset, first doc id) per block and a trailer of the block count and the document count.

A reader parses every document of a block it opens and checks the count against the index, so a damaged index is reported instead of returning a neighbouring document's text.

## Index directories

An index is a directory with one segment per shard (`shard-0000`, `shard-0001`, ...) and an `index.pb` (`IndexManifest`) listing them. `index.pb` is written after every shard is complete.

A passage's global key is `(page id << 16) | ordinal`. Its shard is `XXH3_64(page id, big-endian) mod shards`:

- All passages of an article go to one shard and stay consecutive there. This keeps a term that recurs through an article in runs of gaps of 1.
- The hash is the same in every process.

## Building

`IndexBuilder` (C++) and `osprey.index.IndexBuilder` (Python) follow single-pass in-memory indexing:

1. Passages arrive in corpus order. Each is routed to its shard's queue. When a queue holds 4,096 documents, the reader waits.
2. One worker thread per shard analyses each passage. It appends the passage's postings to in-memory buffers and streams its stored text, lengths and key straight into the shard's segment.
3. When the buffered postings pass the memory budget (1 GiB per shard by default), the worker writes them, sorted by key, to a run file and starts again.
4. When the input ends, every shard reports its document count, length totals and document frequencies. These are summed into the collection's statistics.
5. Each shard merges its runs with a min-heap keyed by (key, run number). It computes block maxima with the collection's statistics and writes postings, dictionary, norms and doc map, then `meta.pb`. The shards do this in parallel.
6. `index.pb` is written last.

A shard built from many runs is byte-identical to the same documents built in memory, which a test checks. Shards scored with collection statistics rank exactly like one index over all documents, which another test checks over 500 random queries.

```bash
python -m osprey.index build --tier S          # $OSPREY_DATA_DIR/corpus/S -> $OSPREY_DATA_DIR/index/S
python -m osprey.index search "$OSPREY_DATA_DIR/index/S" 'river "new york" -title:list'
```

## Queries

```
query  := clause+          clause := ['-'] atom
atom   := word | phrase | 'title:' (word | phrase)
phrase := '"' word+ '"'
```

- Words are analysed with the index's own analyzer.
- Ranked terms are the unique terms of every positive clause, matched in the `text` field.
- Stopwords are dropped from the ranked terms, unless they appear in a phrase or every ranked word is a stopword.
- Phrases and `title:` clauses must match.
- Excluded clauses must not match. A `-` with a space or the end of the query after it is punctuation and is ignored, so "game of thrones - season 7" searches all five words.
- A word that the analyzer splits into several tokens ("e-mail") is a set of ranked terms when positive, and a phrase when it is a filter.
- Queries are limited to 256 bytes and 32 terms. Errors name the byte offset.

### Evaluation

Ranking is document-at-a-time Block-Max WAND (Ding and Suel, 2011) over BM25. The IDF is ln(1 + (N − df + 0.5) / (df + 0.5)) with the collection's N and df. The defaults are k1 = 0.9 and b = 0.4.

At each step:

1. The cursors are ordered by their current document.
2. The pivot is the first cursor at which the sum of list maxima could enter the top k.
3. The cursors up to the pivot move, by reading headers only, to the blocks that could hold the pivot document.
4. If those blocks' maxima cannot enter the top k, the most valuable list jumps past the shortest of those blocks.

Filters (phrases, title terms, exclusions) are checked only for a document that would enter the top k:

- Each phrase position has its own cursor.
- Cursors move by galloping search within a block.
- A phrase matches when some start position p has its i-th word at p + i.

Ties in score break on the global key, so results do not depend on the order in which documents were met. Scores are summed in query-term order, so every algorithm produces bit-identical scores.

A deadline and a cancellation flag are checked every 4,096 steps. A search stopped early returns what it has, marked partial.

Exhaustive OR is the oracle in tests, and WAND without block maxima is kept in `engine/bench/wand.h`. A test compares Block-Max WAND with exhaustive OR on 10,000 random queries. Another test compares filters with a brute-force scan of analysed tokens.

### Snippets

The stored text is analysed again with byte offsets. A 40-token window slides across it, and the window covering the largest total IDF weight of distinct query terms wins. Matched tokens are wrapped in `<mark>` by their byte offsets, and everything else is HTML-escaped.

## Reading

Segments are memory-mapped by default (`IoMode::kMmap`). `PreadSource` reads through the storage `Env` instead, for tests and filesystems where mapping is unwise. The dictionary index, norms and doc map are loaded into memory: for a shard of 1.25 million passages, about 2.5 MB of norms and 10 MB of doc map, plus one key per 32.

[benchmarks.md](benchmarks.md) has the measurements behind the choice. Warm, a read through a long-lived mapping took 0.9 µs where pread took 1.7 µs, and mmap touches only the blocks a cursor decodes, where pread copies a whole list.

## Exporting to other engines

`osprey_index export-ciff <segment directory> <output file>` writes a segment's `text` field in [CIFF](https://github.com/osirrc/ciff), the Common Index File Format that PISA, Anserini, Terrier and JASS read. The schema is `proto/ciff/ciff.proto`:

- a header with the term and document counts, the exact total of field lengths and its average;
- one postings list per term, in bytewise term order, with docids as gaps and term frequencies;
- one record per document, giving its local docid, its global key in decimal, and its length.

Document lengths are the decoded one-byte norms, the lengths Osprey's BM25 scores with, so another engine normalises by the same lengths. Positions and the `title` field are not exported; CIFF has no place for them.

## Limits

- **Segments are immutable.** Deletes and delta segments, with their merge policy, come later. Statistics are frozen per index version, so a new document's terms change no existing score until the next build.
- **Changing k1 or b needs a rebuild.** Block maxima depend on k1 and b. Tuning them uses exhaustive scoring, which ignores block maxima, and the chosen values are then built into the index.
- **A failing disk kills the shard process.** With mmap, a disk error surfaces as SIGBUS instead of a status. Segments are never truncated in place, so only a failing disk causes this.
- **Queries read their lists one at a time.** On an index that is not in memory, io_uring with many reads in flight measured 4 to 10 times faster than either mmap or pread. Using it needs a query engine that prefetches every list of a query at once.
