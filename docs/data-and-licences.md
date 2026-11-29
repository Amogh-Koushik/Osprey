# Data and licences

Osprey downloads every dataset with a script; no data is stored in this repository. Each source below is used under its published licence, and the user interface credits Wikipedia and links every result to its article.

## Sources

| Source | Snapshot | Licence | Used for | Fetched by |
| --- | --- | --- | --- | --- |
| [`wikimedia/wikipedia`](https://huggingface.co/datasets/wikimedia/wikipedia), config `20231101.en` | 2023-11-01 | CC BY-SA 3.0 and GFDL | the corpus: article text, split into passages | `make corpus TIER=<tier>` |
| [Natural Questions, open-domain subset](https://huggingface.co/datasets/google-research-datasets/nq_open) (NQ-open) | as published | CC BY-SA 3.0 | retrieval and answer evaluation (`dev-tune`, `dev-report`), training pairs (`train`) | `make eval-sets` |
| [HotpotQA](https://huggingface.co/datasets/hotpotqa/hotpot_qa), fullwiki dev | as published | CC BY-SA 4.0 | research-agent evaluation | planned |
| [Wikipedia SQL dumps](https://dumps.wikimedia.org/enwiki/) (`page`, `redirect`, `linktarget`, `pagelinks`, `page_props`) | 2026-10-01 | CC BY-SA and GFDL | link graph, redirects, title resolution | planned |
| [Wikipedia clickstream](https://dumps.wikimedia.org/other/clickstream/) | monthly, 2026-08 to 2026-10 | CC0 | popularity | planned |

Wikipedia text is © its contributors and licensed under [CC BY-SA](https://creativecommons.org/licenses/by-sa/3.0/). Passages shown to users keep a link to their source article, which provides the attribution the licence requires; redistributed passages are under the same licence.

## Snapshot dates

The corpus comes from the 2023-11-01 Wikipedia snapshot, the newest English snapshot of the dataset above. The link graph, redirects and popularity come from 2026 dumps and are joined on page id, which Wikipedia keeps when an article is renamed. Articles created after 2023-11-01 are not in the corpus. NQ-open (2018) and HotpotQA (2017) were built on older snapshots, so some gold answers have changed since; evaluation numbers compare systems on the same corpus and are not directly comparable with published results.

NQ-open's 3,610 dev questions are split once, with a fixed seed, into 1,000 for tuning (`dev-tune`) and 2,610 for reported numbers (`dev-report`). Reported numbers are therefore on 2,610 questions, not on the full set used in papers.

## How articles become passages

1. Disambiguation pages are dropped: a title ending in "(disambiguation)", or one of the first three lines ending in "refer to:".
2. The text is split into blocks at blank lines. A block of one short line without final punctuation is a section heading. Tables and lists are removed, and so are the References, External links, See also, Notes, Further reading, Sources, Bibliography, Citations, Footnotes, Explanatory notes, Works cited and General and cited sources sections. Leftover markup (reference tags, templates, wiki links) is removed.
3. Articles with fewer than 50 words left are dropped.
4. Each section is cut into passages of about 100 words (80 to 120) at sentence boundaries; passages never cross a section, and a final passage under 20 words joins the previous one. The source does not mark heading levels, so each passage records only its nearest heading.
5. Passages are written to Parquet sorted by page id and ordinal; the passage key is `page_id << 16 | ordinal`.

## Corpus statistics

| Tier | Articles sampled | Disambiguation dropped | Short dropped | Articles kept | Passages | Words | Words per passage |
| --- | --- | --- | --- | --- | --- | --- | --- |
| CI (synthetic, seed 1) | 10,000 | 500 | 654 | 8,846 | 41,848 | 3,606,946 | 86.2 |
| S (2023-11-01 snapshot) | 20,000 | 904 (4.5%) | 3,774 (18.9%) | 15,322 | 80,157 | 7,407,370 | 92.4 |

Tier S samples 20,000 articles uniformly from nine of the dataset's 41 files, spread evenly over the page-id range, so it is stratified by article age rather than uniform over the whole snapshot. An article counts as short when fewer than 50 words remain after lists, tables and reference sections are removed.
