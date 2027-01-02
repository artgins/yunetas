(performance-history)=
# Performance

A Yuneta release with large changes in its C code is measured before it is
tagged, and a release that moves a lot of code ships a performance report. A
release of small fixes is not measured (since 7.42.1). This page keeps the
history: the trend of the main figures, report after report, and a link to each
report.

Two kinds of figures are kept:

- **A/B figures.** The same benchmark, built with the module of the new release
  and with the module of the release before, the two binaries run alternately
  on one machine. They say what the release changed. A change inside the spread
  of its rounds is noise, and it is called noise. A study compares the release
  with the last release that has a study, never with a tag nobody measured.
  When releases without a study sit between the two, the tags between them are
  built too, and a figure that got slower is measured on each of them until
  the release (and, where it is cheap, the commit) where it appeared is named.
- **Absolute figures.** The benchmarks run on the build of the release at tag
  time. They say what one machine does with the release: records stored per
  second, messages per second, what one operation costs.

A figure that got slower is never left out. It is shown with its reason, as the
CHANGELOG states it: most are the price of a guarantee (a file that survives a
power cut, a record that reaches the disk before a command runs), kept by
decision.

## Reports

| Release | Against | Report | Rendered | Raw figures |
|---------|---------|--------|----------|-------------|
| 7.46.0 | 7.45.0 | no page (a short study) | - | [7.46.0.json](https://github.com/artgins/yunetas/blob/7.46.0/performance/reports/7.46.0.json) |
| 7.45.0 | 7.42.0 | [7.45.0.html](https://github.com/artgins/yunetas/blob/7.45.0/performance/reports/7.45.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.45.0/performance/reports/7.45.0.html) | [7.45.0.json](https://github.com/artgins/yunetas/blob/7.45.0/performance/reports/7.45.0.json) |
| 7.42.0 | 7.41.0 | no page (a short study) | - | [7.42.0.json](https://github.com/artgins/yunetas/blob/7.42.0/performance/reports/7.42.0.json) |
| 7.41.0 | 7.40.0 | no page (a short study) | - | [7.41.0.json](https://github.com/artgins/yunetas/blob/7.41.0/performance/reports/7.41.0.json) |
| 7.40.0 | 7.39.0 | no page (a short study) | - | [7.40.0.json](https://github.com/artgins/yunetas/blob/7.40.0/performance/reports/7.40.0.json) |
| 7.39.0 | 7.38.0 | no page (a short study) | - | [7.39.0.json](https://github.com/artgins/yunetas/blob/7.39.0/performance/reports/7.39.0.json) |
| 7.38.0 | 7.37.0 | no page (a short study) | - | [7.38.0.json](https://github.com/artgins/yunetas/blob/7.38.0/performance/reports/7.38.0.json) |
| 7.37.0 | 7.36.1 | no page (a short study) | - | [7.37.0.json](https://github.com/artgins/yunetas/blob/7.37.0/performance/reports/7.37.0.json) |
| 7.36.1 | 7.36.0 | no page (a short study) | - | [7.36.1.json](https://github.com/artgins/yunetas/blob/7.36.1/performance/reports/7.36.1.json) |
| 7.36.0 | 7.35.0 | [7.36.0.html](https://github.com/artgins/yunetas/blob/7.36.0/performance/reports/7.36.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.36.0/performance/reports/7.36.0.html) | [7.36.0.json](https://github.com/artgins/yunetas/blob/7.36.0/performance/reports/7.36.0.json) |
| 7.35.0 | 7.34.57 | no page (a fix release) | - | [7.35.0.json](https://github.com/artgins/yunetas/blob/7.35.0/performance/reports/7.35.0.json) |
| 7.34.57 | 7.34.15 | no page (a small release) | - | [7.34.57.json](https://github.com/artgins/yunetas/blob/7.34.57/performance/reports/7.34.57.json) |
| 7.34.15 | 7.34.0 | no page (a small release) | - | [7.34.15.json](https://github.com/artgins/yunetas/blob/7.34.15/performance/reports/7.34.15.json) |
| 7.34.0 | 7.33.0 | [7.34.0.html](https://github.com/artgins/yunetas/blob/7.34.0/performance/reports/7.34.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.34.0/performance/reports/7.34.0.html) | [7.34.0.json](https://github.com/artgins/yunetas/blob/7.34.0/performance/reports/7.34.0.json) |
| 7.33.0 | 7.32.3 | no page (a fix release) | - | [7.33.0.json](https://github.com/artgins/yunetas/blob/7.33.0/performance/reports/7.33.0.json) |
| 7.32.3 | 7.32.0 | no page (a fix release) | - | [7.32.3.json](https://github.com/artgins/yunetas/blob/7.32.3/performance/reports/7.32.3.json) |
| 7.32.0 | 7.31.1 | [7.32.0.html](https://github.com/artgins/yunetas/blob/7.32.0/performance/reports/7.32.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.32.0/performance/reports/7.32.0.html) | [7.32.0.json](https://github.com/artgins/yunetas/blob/7.32.0/performance/reports/7.32.0.json) |
| 7.31.1 | 7.31.0 | no page (a fix release) | - | [7.31.1.json](https://github.com/artgins/yunetas/blob/7.31.1/performance/reports/7.31.1.json) |
| 7.31.0 | 7.30.0 | [7.31.0.html](https://github.com/artgins/yunetas/blob/7.31.0/performance/reports/7.31.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.31.0/performance/reports/7.31.0.html) | [7.31.0.json](https://github.com/artgins/yunetas/blob/7.31.0/performance/reports/7.31.0.json) |
| 7.30.0 | 7.29.3 | [7.30.0.html](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.30.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.30.0.html) | [7.30.0.json](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.30.0.json) |
| 7.29.3 | 7.29.2 | no page (a fix release) | - | [7.29.3.json](https://github.com/artgins/yunetas/blob/7.29.3/performance/reports/7.29.3.json) |
| 7.29.2 | 7.29.0 | no page (a fix release) | - | [7.29.2.json](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.29.2.json) |
| 7.29.0 | 7.28.8 | [7.29.0.html](https://github.com/artgins/yunetas/blob/7.29.0/performance/reports/7.29.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.29.0/performance/reports/7.29.0.html) | [7.29.0.json](https://github.com/artgins/yunetas/blob/7.29.0/performance/reports/7.29.0.json) |
| 7.28.8 | 7.28.5 | no page (a short study) | - | [7.28.8.json](https://github.com/artgins/yunetas/blob/7.28.8/performance/reports/7.28.8.json) |
| 7.28.5 | 7.28.4 | no page (a short study) | - | [7.28.5.json](https://github.com/artgins/yunetas/blob/7.28.5/performance/reports/7.28.5.json) |
| 7.28.4 | 7.28.2 | no page (a fix release) | - | [7.28.4.json](https://github.com/artgins/yunetas/blob/7.28.4/performance/reports/7.28.4.json) |
| 7.28.2 | 7.28.0 | no page (a fix release) | - | [7.28.2.json](https://github.com/artgins/yunetas/blob/7.28.2/performance/reports/7.28.2.json) |
| 7.28.0 | 7.27.11 | [7.28.0.html](https://github.com/artgins/yunetas/blob/7.28.0/performance/reports/7.28.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.28.0/performance/reports/7.28.0.html) | [7.28.0.json](https://github.com/artgins/yunetas/blob/7.28.0/performance/reports/7.28.0.json) |
| 7.27.11 | 7.27.10 | no page (a fix release) | - | [7.27.11.json](https://github.com/artgins/yunetas/blob/7.27.11/performance/reports/7.27.11.json) |
| 7.27.10 | 7.27.7 | [7.27.10.html](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.27.10.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.27.10.html) | [7.27.10.json](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.27.10.json) |
| 7.27.7 | 7.27.5 | [7.27.7.html](https://github.com/artgins/yunetas/blob/7.27.7/performance/reports/7.27.7.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.27.7/performance/reports/7.27.7.html) | [7.27.7.json](https://github.com/artgins/yunetas/blob/7.27.7/performance/reports/7.27.7.json) |
| 7.27.5 | 7.27.0 | [7.27.5.html](https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.27.5.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.27.5.html) | [7.27.5.json](https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.27.5.json) |
| 7.27.0 | 7.26.9 | [7.27.0.html](https://github.com/artgins/yunetas/blob/7.27.0/performance/reports/7.27.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.27.0/performance/reports/7.27.0.html) | [7.27.0.json](https://github.com/artgins/yunetas/blob/7.27.0/performance/reports/7.27.0.json) |
| 7.26.9 | 7.26.0 | [7.26.9.html](https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.26.9.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.26.9.html) | [7.26.9.json](https://github.com/artgins/yunetas/blob/7.27.8/performance/reports/7.26.9.json) |
| 7.26.0 | 7.25.22 | [7.26.0.html](https://github.com/artgins/yunetas/blob/7.26.0/performance/reports/7.26.0.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.26.0/performance/reports/7.26.0.html) | [7.26.0.json](https://github.com/artgins/yunetas/blob/7.26.0/performance/reports/7.26.0.json) |
| 7.25.22 | 7.25.21 | [7.25.22.html](https://github.com/artgins/yunetas/blob/7.25.22/performance/reports/7.25.22.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.25.22/performance/reports/7.25.22.html) | [7.25.22.json](https://github.com/artgins/yunetas/blob/7.25.22/performance/reports/7.25.22.json) |
| 7.25.21 | 7.25.20 | [7.25.21.html](https://github.com/artgins/yunetas/blob/7.25.21/performance/reports/7.25.21.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.25.21/performance/reports/7.25.21.html) | [7.25.21.json](https://github.com/artgins/yunetas/blob/7.25.21/performance/reports/7.25.21.json) |
| 7.25.20 | 7.25.5 | [7.25.20.html](https://github.com/artgins/yunetas/blob/7.25.20/performance/reports/7.25.20.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.25.20/performance/reports/7.25.20.html) | [7.25.20.json](https://github.com/artgins/yunetas/blob/7.25.20/performance/reports/7.25.20.json) |
| 7.25.5 | 7.25.4 | [7.25.5.html](https://github.com/artgins/yunetas/blob/7.25.5/performance/reports/7.25.5.html) | [view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.25.5/performance/reports/7.25.5.html) | [7.25.5.json](https://github.com/artgins/yunetas/blob/7.25.5/performance/reports/7.25.5.json) |

The report is one self-contained page (no script, no external file). GitHub
shows it as source code. The "view" link renders it. How a report is made, and
the schema of its `.json`, are in
[`performance/reports/README.md`](https://github.com/artgins/yunetas/blob/7.48.1/performance/reports/README.md).

## The trend

```{figure} ./_static/perf/perf_trend.svg
:alt: Ten small charts, one for each figure of the table below, with one point for each report from 7.25.4 to 7.46.0. The table has the values.
:width: 100%

The main A/B figures, one panel each, on their own scale from zero. The first
report (7.25.5) gives two points: 7.25.4, its baseline, and 7.25.5. Each new
report adds one point.
```

The C_TREEDB open of 7.25.5 compares two separate runs: 7.25.4 (medians of an
earlier run) and 7.25.5 as shipped (the tag-time run). Every other point of the
table is from one alternated A/B run. Each point is the figure its own
report measured, so two neighbouring points are from two runs, days apart:
the A/B of 7.25.20 measured 7.25.5 again, the A/B of 7.25.21 measured
7.25.20 again, the A/B of 7.25.22 measured 7.25.21 again, the A/B of 7.26.0 measured 7.25.22 again, the A/B of 7.26.9 measured 7.26.0 again (7.26.1 to 7.26.8 shipped no report, and it was redone after the release), the A/B of 7.27.0 measured 7.26.9 again, the A/B of 7.27.5 measured 7.27.0 again (7.27.1 to 7.27.4 shipped no report, and 7.27.5's was written the day after the release), the A/B of 7.27.7 measured 7.27.5 again, with 7.27.6 (no report) in the same rotation, the A/B of 7.27.10 measured 7.27.7 again (7.27.8 and 7.27.9 changed no measured code), the A/B of 7.27.11 measured 7.27.10 again, the A/B of 7.28.0 measured 7.27.11 again (7.27.12 to 7.27.21, lite releases of the agent and the controlcenter, are inside it), the A/B of 7.28.2 measured 7.28.0 again (7.28.1, the agents' pid file, is inside it), the A/B of 7.28.4 measured 7.28.2 again (7.28.3, the stop of the agent, is inside it), the short A/B of 7.28.5 measured 7.28.4 again, only the figures of the treedb and of the inter-yuno events, and the short A/B of 7.28.8 measured 7.28.5 again, only the inter-yuno events (7.28.6 and 7.28.7 changed no measured code), the A/B of 7.29.0 measured 7.28.8 again (7.28.9 to 7.28.11 shipped no study and are inside it), the A/B of 7.29.2 measured 7.29.0 again (7.29.1 changed no C of the libraries or yunos, only a comment in `helpers.c` and a new test), the A/B of 7.29.3 measured 7.29.2 again, the A/B of 7.30.0 measured 7.29.3 again, pinned to one CPU for the first time, the A/B of 7.31.0 measured 7.30.0 again (7.30.1 to 7.30.26 shipped no study and are inside it), the A/B of 7.31.1 measured 7.31.0 again, the A/B of 7.32.0 measured 7.31.1 again (7.31.2 to 7.31.29 shipped no study and are inside it), the A/B of 7.32.3 measured 7.32.0 again (7.32.1 and 7.32.2 changed no C of the libraries or the yunos, and are inside it), the A/B of 7.33.0 measured 7.32.3 again (7.32.4 to 7.32.13 shipped no study and are inside it), the A/B of 7.34.0 measured 7.33.0 again, the A/B of 7.34.15 measured 7.34.0 again (7.34.1 to 7.34.14 shipped no study and are inside it), and the A/B of 7.34.57 measured 7.34.15 again (7.34.16 to 7.34.56 shipped no full study and are inside it), the A/B of 7.35.0 measured 7.34.57 again, the A/B of 7.36.0 measured 7.35.0 again, the short A/B of 7.36.1 measured 7.36.0 again, only the figures of the encryption and of the echoes, the short A/B of 7.37.0 measured 7.36.1 again, only a sample of the figures, the short A/B of 7.38.0 measured 7.37.0 again, without the appends of the ctest and the audit records, the short A/B of 7.39.0 measured 7.38.0 again, only the store, the treedb and the queues, and the short A/B of 7.40.0 measured 7.39.0 again, only the network and a sample of the rest, as the short A/B of 7.41.0 did with 7.40.0. The short A/B of 7.42.0 measured 7.41.0 again, only the store, the treedb and the queues, as the short A/B of 7.46.0 did with 7.45.0. Their figures are in the sections below. Between two such
reports a figure can move by a few percent with no change of the code (the
master open of 7.25.20 measured 78.2 ms in its own report and 82.4 ms in the
A/B of 7.25.21, another day): read a trend against the A/B of its report.

| Figure | Unit | 7.25.4 | 7.25.5 | 7.25.20 | 7.25.21 | 7.25.22 | 7.26.0 | 7.26.9 | 7.27.0 | 7.27.5 | 7.27.7 | 7.27.10 | 7.27.11 | 7.28.0 | 7.28.2 | 7.28.4 | 7.28.5 | 7.29.0 | 7.29.2 | 7.29.3 | 7.30.0 | 7.31.0 | 7.31.1 | 7.32.0 | 7.32.3 | 7.33.0 | 7.34.0 | 7.34.15 | 7.34.57 | 7.35.0 | 7.36.0 | 7.36.1 | 7.37.0 | 7.38.0 | 7.39.0 | 7.40.0 | 7.41.0 | 7.42.0 | 7.45.0 | 7.46.0 |
|--------|------|--------|--------|---------|---------|---------|--------|--------|--------|--------|--------|---------|---------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|---------|---------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|--------|
| Appends per second (`test_topic_pkey_integer`, 4 link layouts) | appends/s | 220,120 | 221,588 | 226,720 | 225,883 | 224,185 | 223,864 | 223,770 | 229,502 | 226,311 | 232,605 | 225,186 | 228,739 | 422,850 | 434,385 | 422,318 | - | 430,866 | 429,111 | 419,306 | 430,594 | 411,868 | 428,805 | 433,087 | 423,246 | 433,412 | 412,070 | 432,588 | 433,860 | 425,944 | 431,689 | - | - | - | - | - | - | - | 424,311 | - |
| Open a store as master, 20 000 md2 files (`perf_timeranger2`) | ms | 92.5 | 80.8 | 78.2 | 81.9 | 79.6 | 81.9 | 79.9 | 82.2 | 81.1 | 78.8 | 79.3 | 79.0 | 77.4 | 76.5 | 81.8 | - | 78.5 | 76.0 | 77.1 | 79.7 | 83.0 | 81.2 | 83.6 | 85.0 | 82.3 | 85.5 | 82.5 | 82.6 | 85.7 | 88.6 | - | - | 90.4 | 91.7 | - | - | 92.1 | 92.8 | 98.3 |
| A tm query of one minute of a key | ms | 12.7 | 7.4 (migrated) | 7.35 | 7.66 | 7.47 | 12.8 (every row) | 12.5 | 12.8 | 13.2 | 12.9 | 13.2 | 12.9 | 12.9 | 13.0 | 13.4 | - | 12.9 | 12.9 | 12.6 | 12.7 | 13.7 | 12.6 | 12.9 | 13.4 | 12.8 | 13.7 | 13.2 | 12.9 | 12.9 | 13.8 | - | - | 13.0 | 13.0 | - | - | 13.2 | 12.5 | 13.6 |
| treedb: update a node in memory (`perf_tr_treedb`) | us | 3.92 | 2.92 | 2.32 | 2.32 | 2.41 | 2.49 | 2.29 | 2.46 | 2.36 | 2.36 | 2.37 | 2.43 | 1.14 | 1.14 | 1.22 | 1.16 | 1.18 | 1.17 | 1.18 | 1.14 | 1.17 | 1.13 | 1.16 | 1.18 | 1.16 | 1.18 | 1.19 | 1.16 | 1.12 | 1.13 | - | 1.17 | 1.20 | 1.17 | 1.17 | 1.14 | 1.17 | 1.13 | 1.18 |
| treedb: update a node and save it | us | 11.75 | 10.81 | 7.66 | 7.77 | 7.75 | 7.80 | 7.48 | 7.84 | 7.62 | 7.59 | 7.70 | 7.90 | 4.05 | 4.07 | 4.25 | 4.10 | 4.19 | 4.27 | 4.36 | 4.11 | 4.27 | 4.17 | 4.20 | 4.24 | 4.17 | 4.21 | 4.25 | 4.18 | 4.21 | 4.29 | - | 4.31 | 4.18 | 4.27 | 4.25 | 4.33 | 4.26 | 4.17 | 4.45 |
| treedb: link or unlink two nodes | us | 11.27 | 11.09 | 8.65 | 8.71 | 8.63 | 8.65 | 7.54 | 7.76 | 7.48 | 7.38 | 7.58 | 7.94 | 4.59 | 4.61 | 4.81 | 4.70 | 4.59 | 4.72 | 4.78 | 4.70 | 4.71 | 4.59 | 4.69 | 4.74 | 4.70 | 4.59 | 4.74 | 4.66 | 4.84 | 4.75 | - | 4.76 | 4.65 | 4.67 | 4.62 | 4.79 | 4.68 | 4.73 | 4.99 |
| C_TREEDB: open 40 treedbs whose schema did not change (`perf_c_treedb`) | s | 1.84 | 0.649 | 0.318 | 0.340 | 0.333 | 0.335 | 0.359 | 0.383 | 0.374 | 0.331 | 0.344 | 0.357 | 0.256 | 0.253 | 0.325 | 0.266 | 0.267 | 0.272 | 0.269 | 0.253 | 0.310 | 0.266 | 0.270 | 0.321 | 0.270 | 0.260 | 0.279 | 0.268 | 0.312 | 0.256 | - | - | 0.267 | 0.261 | - | - | 0.262 | 0.258 | 0.314 |
| One agent audit record of 300 bytes (`perf_rotatory`) | ns | 6,194 | 554 | 572 | 593 | 568 | 570 | 579 | 578 | 573 | 572 | 559 | 564 | 564 | 558 | 603 | - | 567 | 571 | 577 | 567 | 605 | 579 | 592 | 606 | 567 | 579 | 584 | 583 | 613 | 597 | - | - | - | - | - | - | - | 571 | - |
| Event loop echo, 1 KB messages (`perf_yev_ping_pong`) | K msg/s | 152.2 | 150.5 | 150.1 | 147.1 | 150.5 | 149.0 | 146.5 | 144.9 | 143.1 | 148.3 | 145.3 | 147.1 | 151.4 | 147.6 | 143.2 | - | - | - | - | 148.9 | 142.0 | 146.3 | 151.9 | 146.8 | 153.5 | 151.9 | 141.6 | 144.6 | 143.7 | 146.1 | 145.0 | 144.9 | 145.3 | - | 143.6 | 145.4 | - | 149.3 | - |
| TCP echo through the gobj stack (`perf_tcp_test4`) | round trips/s | 38,706 | 39,344 | 38,191 | 39,715 | 38,292 | 39,511 | 39,034 | 38,744 | 38,301 | 39,107 | 38,877 | 39,035 | 63,478 | 62,915 | 58,567 | - | 61,798 | 60,964 | 61,740 | 64,160 | 61,380 | 63,330 | 64,537 | 61,432 | 65,136 | 65,037 | 61,707 | 62,394 | 63,094 | 64,176 | 63,666 | 62,910 | 63,494 | - | 64,262 | 63,080 | - | 64,670 | - |

A `-` in the columns of 7.37.0 to 7.42.0 is a figure that its short
study did not measure. The code that such a figure times has no new step in that
release.

The tm query of 7.45.0 is the median of its 16 rounds, because one round took two times more.

A `-` in the 7.46.0 column is a figure that its short study did not measure. The source of what
such a figure times did not change. The master open of 7.45.0 took 96.6 ms the same day, so the 98.3 ms of 7.46.0 is noise.

A `-` in the 7.36.1 column is a figure that its short study did not measure. No
code of 7.36.1 is on its path, and its last measure is the column of 7.36.0.

A `-` in the 7.28.5 column is a figure its short study did not measure: no code
of 7.28.5 is on its path, and its last measure is the column of 7.28.4. The
event loop echo of 7.29.0, 7.29.2 and 7.29.3 is not in the A/B for the same
reason: no code of 7.28.9 to 7.29.3 is on its path (the tag-time runs of 7.29.2
and 7.29.3 measured 147.1 and 147.4 K messages per second).

The column of 7.30.0 is the first one measured pinned to one CPU, and the
machine at rest: the same binary of 7.29.3 measured 63,841 TCP
round trips per second pinned, against 61,740 in its own report. So a move
between the columns 7.29.3 and 7.30.0 says little: read the A/B of 7.30.0
below. The event loop echo is back in the A/B: the kernel changed under it.

The appends of 7.25.20, 7.25.21, 7.25.22, 7.26.0, 7.26.9, 7.27.0, 7.27.5, 7.27.7, 7.27.10, 7.27.11, 7.28.0, 7.28.2 and 7.28.4 are measured on whole-release builds (see
below), not on the four padded links of 7.25.5. The tm query of 7.25.5 to
7.25.22 is the one of a topic its release marked. 7.26.0 has no tm markers
and reads every row of the key (a topic 7.25.22 did not mark took 402 ms).

## What each figure means

| Figure | What it tells a user |
|--------|----------------------|
| Appends per second | How many records one yuno stores per second in a key-indexed timeranger2 topic. It is the write rate of every history, queue and log that Yuneta keeps on disk. |
| Open of a store | The start-up time of a yuno that owns a store (master) or follows one that another yuno writes (replica). |
| tm query | A read of a time range of a key: what a dashboard or a report pays to load one minute of data. |
| Iterator open, page (master, replica) | What a client of a store pays to start reading a key and to pull one page of it, on the yuno that owns the store (master) and on one that follows it (replica). From 7.27.5 on (`perf_timeranger2 read`). |
| treedb update, link, create, delete | The cost of one change in the graph database: a node changed in memory, a node changed and saved, a relation made or undone, a node created or removed. The CPU time of the process, per operation. |
| C_TREEDB open | The start-up of a yuno with many treedbs. With an unchanged schema it is the everyday case. The first open (seed) and the open with a newer schema are one-time costs. |
| Agent audit record | What every command sent to the agent pays to be audited. |
| Log record | What a yuno pays for one line of its log file. |
| Event loop echo | The ceiling of the io_uring event loop alone: 1 KB messages echoed per second, no gobj layer. |
| gobj TCP and TLS echo | Round trips of a JSON message through the whole stack (`C_IOGATE`, `C_TCP_S`, `C_PROT_TCP4H`, `C_CHANNEL`), plain and encrypted, with and without a timeranger2 append per message. |
| treedb reads | What a `list-nodes` or a `get-node` pays: the open of a treedb of 8 000 users, the list of a topic, the view of a node with its links collapsed into references, and its json text. From 7.28.0 on (`perf_tr_treedb_read`). |
| Inter-yuno events | An event sent to a service of another yuno and its answer published back, over a websocket: what every command, every subscription between yunos and every SPA message pays. From 7.28.0 on (`perf_ievent`). |
| MQTT QoS 0 | A publication through the embedded broker and its delivery back to the client that subscribes the topic. From 7.28.0 on (`perf_mqtt`). |
| Publish | `gobj_publish_event()`: one event delivered to N subscribers of one gobj, the in-process message bus. |
| HTTP round trip | One request and its answer through `C_PROT_HTTP_SR` and `C_TCP`, on a connection that stays open: the ceiling of a yuno that only answers HTTP. From 7.30.0 on. |
| Date text | What `approxidate_careful()` pays for one text, the reader behind `tranger2_time_of_text()` and every time a command takes. From 7.30.0 on. |
| Conversion to a named zone | One `gmtime2timezone()` with a zone, used by reports and range helpers. From 7.30.0 on. |
| Parse of an HTTP request | `ghttp_parser` alone, with one read or with reads of 16 bytes, and one huge header: what a peer can make the event loop do. From 7.30.0 on. |
| Secret masking | What a dump or a trace pays to mask its credentials. Only with a trace on. From 7.30.0 on. |
| rkey of a store | What an append pays while a list with an `rkey` (a PCRE2 regex that selects keys) is open, and how a costly `rkey` ends: given up at its budget, or refused at 2 s. From 7.32.0 on (`perf_timeranger2 rkey`). |
| Timer arm and disarm | What a protocol pays to arm and disarm a `C_TIMER` with every frame, in a yuno that keeps 100, 1 000 or 10 000 timers armed (one or more for each connection). The only figure that grows with the connections of a yuno. From 7.34.0 on (`perf_c_timer`). |
| Message through a queue gate | A message saved in the persistent queue of a `C_QIOGATE`, sent to its peer and acked: what a gate that must not lose a message pays for each one. From 7.34.0 on (`perf_qiogate`). |
| MQTT connection | A device that connects to the embedded broker, subscribes a topic and disconnects: its session, its subscription and its queues opened and closed. Wall clock, most of it the disk. From 7.34.15 on (`perf_mqtt_churn`). |
| Create in a `rowid` topic, keys of a store | A node created in a treedb topic whose ids the treedb gives (`perf_tr_treedb`, `create_rowid`), and a store of 4 000 keys: the first append of each, the load of all of them, and the descriptors the process keeps open (`perf_timeranger2 keys`). From 7.34.0 on. |
| Encryption, compression, lists of records | What a store pays to encrypt each record, what its old files save on the disk when they are compressed, and what an append costs when the records go in lists. All of them are off by default. From 7.36.0 on (`perf_timeranger2 cipher`, `compress` and `batch`). |
| Live replica | How far behind its store a replica in another process is, and the CPU of the store, of the sender and of the keeper. From 7.45.0 on (`perf_replica`). |
| Binary size | Each yuno is one fully static executable. The size includes OpenSSL and the whole framework. |

## 7.46.0 against 7.45.0

7.46.0 completes the encryption at rest, which stays off by default. Of the 119 objects of the SDK
libraries, 16 have other machine code. The source of the append of a record is the same. The read of
a record, the feeds of a replica, the files of a treedb and the open of the queue of a gate changed. The study
measures the store, the treedb and the queues: 59 figures. One phase of it encrypts its store.
This release has no report page. Its figures are here and in its `.json`.

The study measures 7.46.0 against 7.45.0, the last release with a study, before
the tag. The 7.46.0 side is the commit `371267c24` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.46.0.svg
:alt: The change of the time one operation takes, 7.46.0 against 7.45.0, for 59 figures. 57 of them are inside their noise and two are slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds, red is slower.
```

57 of the 59 figures are inside their noise. The executable of a yuno is 135 to 161 KB larger, and the agent is
544 KB larger, because it has the copies of the keys.

Two figures are slower:

| Figure | 7.45.0 | 7.46.0 | In five places of the executable |
|---|---|---|---|
| Update a treedb node and save it | 4.36 us | 4.45 us | From 2.5 % to 7.8 % slower |
| Load an encrypted record of a group with its own keys | 1.92 us | 2.02 us | From 2.6 % faster to 3.7 % slower |

It is not more work. Each run takes the same instructions in the two releases, and the update makes the same system
calls. No function of the two paths has another source. The second figure is the place of the code, and
7.42.0 moved it in the same way.

The update is slower in the five places, so it is a small loss of 7.46.0, of 0.1 to 0.2 us. It goes with the library of
the store: 7.45.0 linked with the `timeranger2` of 7.46.0 has the loss, and 7.46.0 linked with the one of 7.45.0 does
not. That library has new code between its functions, and the functions of an update are in other places of the memory.

### The files of a treedb

The study has no figure of the files of a treedb, so they were measured apart, with a file of 32 MB. 7.46.0 looks at the bytes of each file
in clear that it reads, and its sha256 is faster. A file is written in 111 ms, and
in 216 ms with the sha256 of 7.45.0. This machine has the SHA instructions. In a CPU with no such instructions, the
sha256 of the same file takes 103 ms where the one of 7.45.0 takes 114 ms (Xeon E-2274G), and 139 ms where it takes 176 ms (Xeon E5-1620 v2).

## 7.45.0 against 7.42.0

7.45.0 closes the review of the C kernel. Almost all of it is corrections, in every library, so the study
measures all of it: 91 figures. It answers two questions: what the corrections cost, and what a live
replica costs.

The study measures 7.45.0 against 7.42.0, the last release with a study, before
the tag. The 7.45.0 side is the commit `b0e2c88a4` of `main`, the code of the release. Each release has
its external libraries: 7.45.0 has `liburing` 2.16, and 7.42.0 has 2.15. The study ran 8 rounds, each binary
pinned to one CPU, and 8 more rounds of the benchmarks where a figure left its noise.

```{figure} ./_static/perf/perf_change_7.45.0.svg
:alt: The change of the time one operation takes, 7.45.0 against 7.42.0, for 91 figures. 65 of them are inside their noise, 13 are 1 to 5% faster and 13 are 1 to 7% slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.45.0.svg
:alt: Operations per second on one core in 7.45.0: 424,311 appends, 339,958 appends with a live reader, 629,891 records read, 450,613 records read page by page, 149,279 event loop echoes, 97,038 with an append, 64,670 TCP echoes, 48,982 with an append, 46,784 TLS echoes, 37,433 with an append, 12,161 BFF logins, 30,004 inter-yuno event round trips, 46,215 MQTT QoS 0 round trips and 73,494 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

### What got slower

| Figure | 7.42.0 | 7.45.0 | Change | Cause |
|--------|--------|--------|--------|-------|
| First open of 40 new treedbs | 9.50 s | 10.15 s | +6.9% | The file of the schema reaches the disk before its name |
| Open of a store of 20 000 files, as master | 87.7 ms | 92.8 ms | +5.7% | It looks for records that a power cut left in zeros |
| Open of a store of 20 000 files, as replica | 101.3 ms | 106.9 ms | +5.5% | The same |
| Append in lists of 100 records, per record | 0.99 us | 1.02 us | +3.1% | The place of the code |
| Append in lists of 20 records, per record | 1.13 us | 1.16 us | +2.7% | The place of the code |
| Append in lists of 5 records, per record | 1.48 us | 1.51 us | +1.7% | The place of the code |
| Event loop echo with an append | 99.2 K/s | 97.0 K/s | +2.3% | The place of the code |
| Appends that fill 30 files | 1232 ms | 1260 ms | +2.3% | The place of the code |
| Appends that make 20 000 new files | 1305 ms | 1328 ms | +1.8% | The place of the code |
| Append with a live list and an `rkey` | 2.42 us | 2.47 us | +1.9% | The list is held while it takes the record, and the place of the code |
| Append with a live list, no `rkey` | 2.93 us | 2.97 us | +1.2% | The same |
| Load of a key in order, plain files | 2.88 us | 2.92 us | +1.2% | The place of the code |
| Mask the secrets of a small JSON | 1227 ns | 1240 ns | +1.1% | The place of the code |

The first three buy something, and the three are for a power cut:

- ext4 can write the size of a file and not its last bytes. Then the last record of a key is zeros. Before,
  a load of the whole key failed. Now the open asks it, 0.25 microseconds for each recent file.
- A new treedb writes the file of its schema. Now two syncs more put it in the disk before it takes its name, 16
  milliseconds for each treedb in this machine. A power cut leaves the old file or the new one. It is paid one time
  for each schema. The open of a treedb with the same schema costs the same as before.

The others are from 0.01 to 0.2 microseconds for each operation. The runs of the appends make 0.1 to 0.2% more
instructions, and the event loop echo makes 2% fewer. So most of it is the place of the code in the executable.
The study linked the same objects of each release in five places, to see it:

| Figure | In five places of the executable |
|---|---|
| Append of a record, one by one | From 2.4% slower to 1.7% faster |
| Append of an encrypted record | From 2.2% slower to 2.0% faster |
| HTTP round trip | From 2.1% slower to 2.6% faster |
| Append in lists of 100 records, per record | From 2.8% to 5.3% slower |
| Event loop echo with an append | From 0.5% to 2.1% slower |

The last two are slower in the five places, so they are a small loss of 7.45.0. The first three are noise.

Thirteen figures are 1 to 5% faster: the first page of a key, the load of an encrypted record, and the TCP and MQTT
echoes are some of them. No code of their path does less work, so the study does not claim them.

The stripped yunos are 112 to 134 KB larger (1%). The agent is 193 KB larger, and `archive_keeper` 156 KB.

### What a live replica costs

`perf_replica` is a benchmark new in 7.45.0. A store with 10 000 keys takes 10 000 records each second, as
10 000 devices that say where they are one time each second. Another process follows it, joined by TCP. It is the
worst case, because each round of the journal has a change in every file. These are the means of three runs of 60
seconds, with the three processes in the same machine:

| What | Value |
|---|---|
| CPU of the store, with no replica | 21% of one core |
| CPU of the store, with its journal | 32% of one core |
| CPU of the sender | 16% of one core |
| CPU of the keeper | 27% of one core |
| From a round to the answer that it is in the disk of the replica | 0.37 s |
| The most that the replica was behind, in a checkpoint of the keeper | 3.4 to 4.0 s |

At the end of each run, the replica was the store, file by file. A replica is off by default.

## 7.42.0 against 7.41.0

In 7.42.0 a second machine can keep a live replica of a store. Of the 119 objects of the SDK
libraries, seven have other machine code, and six are new (the journal, the two sides of the
replica, its check and its promotion). All of them are of the store, of the treedb and of the
yuno. An append notes the two files that it writes, for the journal. With no journal, which is
the default, the note ends at once. The study measures the store, the treedb and the queues, with
no journal: 59 figures. This release has no report page. Its figures are here and in its `.json`.

The study measures 7.42.0 against 7.41.0, the last release with a study, before
the tag. The 7.42.0 side is the commit `b0864f73f` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.42.0.svg
:alt: The change of the time one operation takes, 7.42.0 against 7.41.0, for 59 figures. 52 of them are inside their noise, four are faster and three are slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

52 of the 59 figures are inside their noise, and all the appends are among them. The executable of a yuno is
103 to 107 KB larger, and the agent is 103 KB larger. `archive_sender` is 390 KB larger and `archive_keeper` is
630 KB larger, because they have the new work.

Three figures are slower, by 1.8 to 4.4 %. The three are reads:

| Figure | 7.41.0 | 7.42.0 | In five places of the executable |
|---|---|---|---|
| Load an encrypted record of a group with its own keys | 1.88 us | 1.97 us | From 1.0 % faster to 5.0 % slower |
| Load a record of a compressed file | 2.69 us | 2.77 us | From 0.5 % to 3.8 % slower |
| The first page of a key, with no compression | 7.24 us | 7.38 us | From 0.1 % to 2.2 % slower |

It is not more work. The runs of the encryption and of the compression take the same instructions and, in total,
the same cycles: the other parts of the run gain what these reads lose. No function that reads a
record has other instructions. So the cause is the place of the code and of the data. The load from a
compressed file is the least clear of the three, because it is slower in the five places.

Four figures of the treedb are faster, by 1 to 4.4 %. Two of them, the saved update and the link, give
back what 7.41.0 lost. It is also the place of the code, and the study does not claim them.

## 7.41.0 against 7.40.0

In 7.41.0 the copies of the stores go to another machine. Of the 113 objects of the SDK
libraries, five have other machine code, and two are new (`tr2_listing` and `tr2_ship`). The
functions that changed are of the start, of the copies and of the status of a yuno. No
function that carries a message, or that appends or reads a record, has other instructions. The
study measures the protocols, the queues and a sample of the rest: 32 figures. This
release has no report page. Its figures are here and in its `.json`.

The study measures 7.41.0 against 7.40.0, the last release with a study, before
the tag. The 7.41.0 side is the commit `529c73b35` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.41.0.svg
:alt: The change of the time one operation takes, 7.41.0 against 7.40.0, for 32 figures. 27 of them are inside their noise, one is faster and four are slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

27 of the 32 figures are inside their noise. The executable of a yuno is 10 to 18 KB larger,
and the agent is 50 KB larger. `archive_sender` and `archive_keeper`, that have the new work, are
350 KB larger.

Four figures are slower, by 1.3 to 2.7 %:

| Figure | 7.40.0 | 7.41.0 | In five places of the executable |
|---|---|---|---|
| Update a treedb node and save it | 4.28 us | 4.33 us | From 1.4 % faster to 1.7 % slower |
| Link or unlink two treedb nodes | 4.66 us | 4.79 us | From 0.4 % faster to 2.5 % slower |
| TCP echo, round trips per second | 64,771 | 63,080 | From 1.2 % faster to 5.1 % slower |
| A message through a `C_QIOGATE` | 14.3 us | 14.5 us | From 2.3 % faster to 1.3 % slower |

It is not more work. The runs of these benchmarks take the same instructions, with a difference of
0.1 %. The study linked the same objects in five places of the executable, and the last
column has the result. All the places together are inside the noise. So the cause is the
place where the linker puts the code. The link of two nodes is the least clear of the four: it
is slower in four of the five places.

## 7.40.0 against 7.39.0

In 7.40.0 a connection that closes does not lose its last bytes, and what is held for a
peer that does not read can have a bound. Of the 111 objects of the SDK libraries, 12
have other machine code, and one is new (`tr2_stats`). All of them are of the network,
but `C_TRANGER`. The study measures the protocols, the queues and a sample of the
rest: 32 figures. This release has no report page. Its figures are here and in its `.json`.

The study measures 7.40.0 against 7.39.0, the last release with a study, before
the tag. The 7.40.0 side is the commit `70ca352f9` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.40.0.svg
:alt: The change of the time one operation takes, 7.40.0 against 7.39.0, for 32 figures. 31 of them are inside their noise and one, the HTTP round trip, is slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

31 of the 32 figures are inside their noise. The executable of a yuno is 66 to 74 KB larger,
and the agent is 180 KB larger.

One figure is slower. An HTTP round trip, client and server in one process, goes from 75,472 to
73,505 round trips per second, which is 2.6 % less. This figure is from a run of its own, with
10 rounds. Most of it is not more work. The study linked the same objects in five places of
the executable. In three of the places 7.40.0 is 0.1 to 0.4 % slower, and in the other two it
is 2.4 and 4.1 % slower. The new work is about 340 instructions for each round trip, 0.5 % of
the total.

## 7.39.0 against 7.38.0

In 7.39.0 a store that works has a coherent copy, and the copy a restore. Of the 110
objects of the SDK libraries, five have other machine code, and one is new
(`tr2_copy`). All of them are of the store and of the treedb. The functions that append
or read a record have no new step: the store tells the copy only the files that it opens,
makes, renames or removes. The study measures the store, the treedb and the
queues: 59 figures. This release has no report page. Its figures are here and in
its `.json`.

The study measures 7.39.0 against 7.38.0, the last release with a study, before
the tag. The 7.39.0 side is the commit `84ab30cf8` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.39.0.svg
:alt: The change of the time one operation takes, 7.39.0 against 7.38.0, for 59 figures. 48 of them are inside their noise, 3 are faster and 8 are slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

48 of the 59 figures are inside their noise. A message through a `C_QIOGATE` goes from
14.3 to 14.2 us. The executable of a yuno is 170 KB larger, and the agent is
180 KB larger.

Eight figures are slower, by 1 to 2.6 %. The largest one is the update of a treedb node that is
saved: from 4.16 to 4.27 us. An append of an encrypted record goes from 2.68 to 2.71 us. It is
not more work. The function that writes a record has the same machine code, and the runs of
the encrypted store take 0.1 % fewer instructions. The study linked the same objects in
five places of the executable. The update of the node goes from 2.2 % faster to 3.2 % slower,
and all the places together give 0.3 %, which is noise. The append of an encrypted record is
0.6 to 1.7 % slower in the five places, with 1.5 % more misses of the instruction cache. The
read of an encrypted record is 4.5 to 5.7 % faster, and gives back what 7.38.0 lost. It has the
same cause, and the study does not claim it.

## 7.38.0 against 7.37.0

In 7.38.0 a yuno says its status to its agent, the servers and the queues say
their faults, and a store says which SDK can open it. Of the 109 objects of the
SDK libraries, 11 have other machine code. The functions that carry a message, and the
ones that append or read a record, have no new step. The study runs the benchmarks
that link the changed objects: 65 figures. This release has no report page.
Its figures are here and in its `.json`.

The study measures 7.38.0 against 7.37.0, the last release with a study, before
the tag. The 7.38.0 side is the commit `e05a88239` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.38.0.svg
:alt: The change of the time one operation takes, 7.38.0 against 7.37.0, for 65 figures. 57 of them are inside their noise, 4 are faster and 4 are slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

57 of the 65 figures are inside their noise. The round trip between two yunos goes
from 30,020 to 29,750 per second, and a message through a `C_QIOGATE` takes 14.4 us,
as before. The executable of a yuno is 62 KB larger, and the agent is 184 KB larger.

Four figures are slower: the read of an encrypted record (from 1.76 to 1.84 us, and
from 1.82 to 1.90 us with the keys of a group), its append (from 2.62 to 2.69 us), and the read of a
compressed file (from 2.59 to 2.61 us). It is not more work. The two releases run the same
instructions, and the function that reads a record has the same machine code. The study
linked the same objects in five places of the executable. In the first place 7.38.0
takes 1.75 % more cycles, and in the last one 2.3 % fewer. The misses of the
instruction cache go with it. The four figures that are faster have the same
cause, and the study does not claim them.

## 7.37.0 against 7.36.1

7.37.0 removes from the API what was left of the memory manager of V6. Of the
109 objects of the SDK libraries, two have other machine code: `gbmem` and
`entry_point`. The functions that changed in them run one time, at the start of
a process. The functions that give and free memory have the same instructions.
So this is a short study. It runs the benchmarks that ask for most memory, and
two echoes: 18 figures. This release has no report page. Its figures are here and
in its `.json`.

The study measures 7.37.0 against 7.36.1, the last release with a study, before
the tag. The 7.37.0 side is the commit `4c69d4959` of `main`, the code of the release.
The external libraries are the same. The study ran 6 rounds, each binary pinned
to one CPU.

```{figure} ./_static/perf/perf_change_7.37.0.svg
:alt: The change of the time one operation takes, 7.37.0 against 7.36.1, for 18 figures. All of them are inside their noise.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

All 18 figures are inside their noise. The round trip between two yunos goes from
30,040 to 30,068 per second, and the update of a treedb node that is saved from
4.32 to 4.31 us. The executable of a yuno is 0.6 KB smaller.

## 7.36.1 against 7.36.0

7.36.1 leaves no key of a store in a core dump, in every processor. Of the 109
objects of the SDK libraries, three have other machine code. `tr2_cipher` and
`tr2_secret` zero 4 KB of the stack after each encrypted record. `yev_loop` has
one more condition for the events that are stopped. So this is a short study. It
runs the encryption of a store (the phase `cipher` of `perf_timeranger2`), the
echoes of the event loop, and the TCP and TLS echoes: 12 figures. The other
figures run no changed code. This release has no report page. Its figures are
here and in its `.json`.

The study measures 7.36.1 against 7.36.0, the last release with a study, before
the tag. The 7.36.1 side is the commit `c1d0c5d0d` of `main`, the code of the release.
The external libraries are the same. The study ran 8 rounds, each binary pinned
to one CPU, with a load average of 0.6 to 1.3.

```{figure} ./_static/perf/perf_change_7.36.1.svg
:alt: The change of the time one operation takes, 7.36.1 against 7.36.0, for 12 figures. Ten are inside their noise. The load of an encrypted record is 1.6% slower (1.74 to 1.76 us). The TLS echo is 1% faster, because of the place of the code.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

The price:

| Figure | 7.36.0 | 7.36.1 | Change | What it buys |
|--------|--------|--------|--------|--------------|
| Load of an encrypted record | 1.736 us | 1.764 us | +1.6 % (t = 3.9) | No key of the store in a core dump. The wipe of the stack takes 24 ns alone |

The append of an encrypted record pays the same wipe, inside its noise (2.62 to
2.63 us). A store with no keys pays nothing. The TLS echo is 1 % faster (t =
3.7), and no code of 7.36.1 is on its path. That is the place of the code in the
executable, and the study does not claim it.

## 7.36.0 against 7.35.0

In 7.36.0 timeranger2 can encrypt its records on the disk, compress its old
files, and save many records in one write. All of it is off by default. The
study answers two questions: what each feature costs or saves, and what the
release did to the speed of a yuno that uses none of them.

The 7.36.0 side is the commit `981fbfc30` of `main`, the code of the release.
Of the 105 objects of the SDK libraries, 10 have other machine code, and four
are new. The external libraries are the same, plus zstd. The study ran 6
rounds, each binary pinned to one CPU, with a load average of 1.0 to 1.1.

### What the new features cost and save

| What | Plain | With the feature | Change |
|------|-------|------------------|--------|
| Append to one key, encrypted | 2.08 us | 2.65 us | +27% |
| Append to one key, with the key of a group | 2.08 us | 2.93 us | +41% |
| Append over 500 keys, encrypted | 3.11 us | 3.79 us | +22% |
| Load of a record, encrypted | 1.26 us | 1.73 us | +38% |
| Size of 200 000 records of a device, compressed | 39.1 MB | 4.4 MB | 8.9 times smaller |
| Load of a key in order, compressed | 2.75 us | 2.61 us | -5% |
| One record here and one there, compressed | 7.26 us | 39.67 us | 5.5 times slower |
| Append in lists of 20 records | 2.28 us | 1.12 us | 2.0 times faster |
| Append in lists of 100 records | 2.28 us | 0.98 us | 2.3 times faster |

The records of the encryption have about 60 bytes. That is the worst case,
because most of the cost is per record: about 0.6 microseconds for each append.
One core still stores about 380,000 encrypted records per second.

### A yuno that uses none of them

```{figure} ./_static/perf/perf_change_7.36.0.svg
:alt: The change of the time one operation takes, 7.36.0 against 7.35.0. 67 of the 82 figures are inside their noise. One is 2% faster, the open of a filtered iterator as a replica. The slower ones: the open of a store as master (81.1 to 88.6 ms) and as replica (95.5 to 102.6 ms), the open of a treedb of 8 000 users (26.9 to 28.4 us per user), the first load over 4 000 keys (20.4 to 21.4 us per key), the appends that fill new files (1271 to 1321 ms and 1217 to 1243 ms), the append with a live list (2.89 to 2.97 us), a message through a queue gate (13.89 to 14.31 us), and four network echoes by 2 to 3%.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.36.0.svg
:alt: Operations per second on one core in 7.36.0: 431,689 appends, 350,210 appends with a live reader, 634,521 records read, 458,461 records read page by page, 146,093 event loop echoes, 97,119 with an append, 64,176 TCP echoes, 48,109 with an append, 46,172 TLS echoes, 37,430 with an append, 12,056 BFF logins, 29,919 inter-yuno event round trips, 45,268 MQTT QoS 0 round trips and 75,746 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

67 of the 82 figures are inside their noise. These are the ones that got
slower, with their cause:

| Figure | Change | Cause |
|--------|--------|-------|
| Open of a store of 20 000 files, as master | +9.1% | It looks for lost records |
| Open of a store of 20 000 files, as replica | +7.5% | It looks for lost records |
| Open of a treedb of 8 000 users | +5.6% | It looks for lost records |
| First load of a list over 4 000 keys | +5.1% | It looks for lost records |
| Appends that make 20 000 new files | +3.9% | Each new file asks if it is compressed |
| Appends that fill 30 files | +2.1% | The same |
| A message through a queue gate, one by one | +3.0% | The gate looks at the time of each message |
| A message through a queue gate, acks by 100 | +2.9% | The same |
| Append with a live list, no `rkey` | +2.7% | 0.7% more instructions, and the place of the code |
| Appends per second with a live reader | +2.0% | The same |
| TCP echo with an append | +3.1% | The place of the code |
| Event loop echo with an append | +2.7% | The place of the code, and some of the append |
| MQTT QoS 0 round trips | +2.2% | The place of the code |
| TLS echo | +1.7% | The place of the code |

The first two causes of work buy something:

- A power cut can leave the row of a record without its content. The open of a
  store now looks for those rows in the last files of each key, 1 to 5
  microseconds for each key. Before, the store opened with lost records, and
  nobody knew.
- `C_QIOGATE` now looks at the time of a message before it saves it, about 0.3
  microseconds. A message with a bad time is refused alone. Before, the queue
  stopped taking messages because of it.

An append asks once for each new file if a compressed one is there. It costs
about 2.5 microseconds, and a key makes one file each day.

The network does no more work. The TCP, TLS and MQTT echoes run the same number
of instructions in the two releases, within 0.4%, and the event loop echo runs
1.7% fewer. The study made two more measures:

- It linked the same objects of each release in five places. The TLS echo is
  0.1% to 3.5% slower, and the TCP echo with an append goes from 0.1% faster to
  3.4% slower.
- It linked 7.35.0 with the event loop of 7.36.0, the only object of the path
  of a TLS echo that changed. That binary is as fast as 7.35.0: its TCP, TLS
  and MQTT echoes are between -0.1% and +0.5%.

Each yuno is linked in its own way, so a yuno can have these costs or not.

The stripped yunos are 0.54 MB larger (5%): the cipher code and zstd. The agent
is 0.56 MB larger.

## 7.35.0 against 7.34.57

7.35.0 is the corrections of a review of 7.34.57. Of the 105 objects of the
SDK libraries, 17 have other machine code: `timeranger2`, `tr_treedb`,
`c_auth_bff`, `c_authz`, `c_ievent_srv`, `c_node`, `c_qiogate`, `c_resource2`,
`c_task`, `c_task_manager`, `c_yuno`, `run_command`, `ydaemon`, `helpers`,
`rotatory`, `c_mqtt_broker` and `c_prot_mqtt2`. The external libraries are the
same. This release has no report page. Its figures are here and in its `.json`.

The study measures 7.35.0 against 7.34.57, the last release with a study,
before the tag. The 7.35.0 side is the commit `43033e5b7` of `main`, the C code
of the release. The study ran 8 rounds, each binary pinned to one CPU, with a
load average of 0.8 to 3.2.

```{figure} ./_static/perf/perf_change_7.35.0.svg
:alt: The change of the time one operation takes, 7.35.0 against 7.34.57. 77 of the 82 figures are inside their noise. Three are faster: a message through a queue gate, acknowledged one by one (14.50 to 13.98 us) or in batches (13.71 to 13.30 us), and the append of a known key while a list with a costly rkey is open (4.33 to 3.82 us). Two are slower because of the place of the code: the read of an ISO date (96.1 to 99.2 ns) and the parse of an HTTP request (1,656 to 1,709 ns).
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.35.0.svg
:alt: Operations per second on one core in 7.35.0: 425,944 appends, 352,545 appends with a live reader, 619,855 records read, 453,424 records read page by page, 143,650 event loop echoes, 96,134 with an append, 63,094 TCP echoes, 48,146 with an append, 45,530 TLS echoes, 36,269 with an append, 11,718 BFF logins, 29,931 inter-yuno event round trips, 45,796 MQTT QoS 0 round trips and 73,203 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

77 of the 82 figures are inside their noise. The study measured the benchmarks
of the figures that left it again, with 10 more rounds. These are the figures
that changed, with the 18 rounds together:

| Figure | Change | Rounds | t | Verdict |
|--------|--------|--------|---|---------|
| A message through a queue gate, acknowledged one by one (`perf_qiogate`) | -3.6% | 18 | -5.03 | Faster |
| A message through a queue gate, acknowledged in batches (`perf_qiogate`) | -3.0% | 18 | -5.10 | Faster |
| Append of a known key, costly `rkey` (`perf_timeranger2`) | -11.7% | 18 | -7.83 | Faster, for the most part the place of the code |
| Read an ISO date (`perf_micro`) | +3.2% | 18 | 5.25 | Slower, the place of the code |
| Parse an HTTP request (`perf_micro`) | +3.2% | 18 | 3.00 | Slower, the place of the code |

`C_QIOGATE` sends the json that its queue saved when nobody else holds it. Up
to 7.34.57 it sent a copy of each message.

The append with a costly `rkey` is the figure that got slower in 7.34.57
because of the place of its code. The study linked the same objects in six
places. The append takes 3.84 to 4.62 us in 7.34.57, and 3.81 to 4.10 us in
7.35.0. `timeranger2.c` has other machine code in 7.35.0, and the study does not
separate its part.

The two slower figures do no more work. The functions of the dates and the
HTTP parser have the same machine code in the two releases, and run the same
instructions:

- To read a date, one call runs 1,535 instructions in the two releases. The
  study linked the objects of 7.34.57 again, in another order. That 7.34.57
  takes 3.4% more cycles than the first one, and 7.35.0 takes 3.1% more. The
  cost is about 3 ns a date.
- The parse of a request was measured with the same objects in six places. It
  is 1.1% to 1.6% slower in four of them, and the same in two. The cost is about
  50 ns a request.

Each yuno is linked in its own way, so a yuno can have these costs or not. The
release ships them as they are.

The stripped yunos are 4 to 12 KB larger (0.1% or less). The agent is 21 KB
larger (0.2%).

## 7.34.57 against 7.34.15

In 7.34.57 a replica of a treedb follows its master, `C_AUTHZ` drops the
sessions of a user disabled or deleted in each yuno that shares the store, and
PCRE2 is 10.50. 7.34.16 to 7.34.56 shipped no full study, so this one covers
them. Of the 105 objects of the SDK libraries, 11 have other machine code:
`tr_queue`, `tr_treedb`, `openssl`, `ytls`, `c_authz`, `c_ievent_srv`,
`c_qiogate`, `ydaemon`, `helpers`, `json_scan` and `mbus_telegram`. This
release has no report page. Its figures are here and in its `.json`.

The study measures 7.34.57 against 7.34.15, the last release with a study,
before the tag. The 7.34.57 side is the commit `b61126736` of `main`, the code
of the release before its version commit. The study ran 8 rounds, each binary
pinned to one CPU, with a load average of 1.1 to 2.2. Each side has the
linux-ext-libs of its release: 1.37 for 7.34.15 and 1.38 for 7.34.57. The two
versions differ in PCRE2: 10.49 and 10.50.

```{figure} ./_static/perf/perf_change_7.34.57.svg
:alt: The change of the time one operation takes, 7.34.57 against 7.34.15. 81 of the 82 figures are inside their noise. One left it, slower: the append of a known key while a list with a costly rkey is open, 3.89 to 4.43 us, because of the place where the linker puts the code.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.34.57.svg
:alt: Operations per second on one core in 7.34.57: 433,860 appends, 353,579 appends with a live reader, 640,010 records read, 457,197 records read page by page, 144,630 event loop echoes, 98,536 with an append, 64,181 TCP echoes, 47,884 with an append, 47,227 TLS echoes, 35,276 with an append, 11,903 BFF logins, 29,486 inter-yuno event round trips, 46,377 MQTT QoS 0 round trips and 75,073 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

81 of the 82 figures are inside their noise. In the first 8 rounds, four
figures left it: three faster and one slower. The study measured the four
again, with 10 more rounds. The three faster ones went back inside their
noise (the TCP echo, the read of an ISO date, and the mask of a json of 2 000
dicts), so the study does not claim them. One figure stays slower:

| Figure | Change | Rounds | t | Verdict |
|--------|--------|--------|---|---------|
| Append of a known key, costly `rkey` (`perf_timeranger2`) | +13.8% | 18 | 3.58 | Slower, the place of the code |

This figure is 200 appends while a list is open whose `rkey` reaches the limit
of a match. An append takes 4.43 us instead of 3.89 us. The appends with no
`rkey` and with a normal `rkey` are inside their noise.

The release does no more work there. `timeranger2.c` has the same machine code
in the two releases. PCRE2 10.50 alone takes 2.1% more to judge one key (11.6
to 11.85 us), which is about 5 of the 80 us that the 200 appends lose. The
rest is the address that the linker gives to the functions. The study linked
the same objects in seven places, with a padding of 0 to 3,120 bytes after the
object of the benchmark, and ran the `rkey` phase 5 to 15 times in each:

| Padding (bytes) | 7.34.15 (us) | 7.34.57 (us) | Change |
|-----------------|--------------|--------------|--------|
| 0 | 3.88 | 4.39 | +13.2% |
| 16, 32 and 48 (the same place) | 3.77 | 4.33 | +15.0% |
| 320 | 3.87 | 4.35 | +12.6% |
| 576 | 3.86 | 4.29 | +11.3% |
| 1,072 | 3.83 | 3.78 | -1.2% |
| 2,096 | 3.77 | 3.77 | -0.2% |
| 3,120 | 3.81 | 3.84 | +0.6% |

7.34.57 is slower in four places and the same in three. Each yuno is linked in
its own way, so a yuno can have this cost or not. It is about 0.5 us an append,
and only with a costly `rkey`. The release ships it as it is.

The follow of a replica has no figure of its own: no benchmark opens a treedb
as a replica. The figures of a treedb that is the master are inside their
noise.

The stripped yunos are 9 to 13 KB larger (0.1%). The agent is 222 KB larger
(2%), with the commands that it got from 7.34.16 on. The control center is
85 KB smaller: 7.34.38 took the scenarios out of it.

## 7.34.15 against 7.34.0

7.34.15 adds `C_TASK_MANAGER`, the long tasks of a yuno as a service, and
changes `C_TASK`. No figure runs them. 7.34.1 to 7.34.14 shipped no study, so
this one covers them. Their C changed the agent22, the controlcenter and
`webstats`, which no figure runs, and added `yuneta_getgrgid()` to `helpers.c`
(7.34.4). Of the 104 objects of the SDK libraries, only `c_task.c.o`,
`yunetas_register.c.o` and `helpers.c.o` have other machine code, and
`c_task_manager.c.o` is new. This release has no report page. Its figures are
here and in its `.json`.

The study measures 7.34.15 against 7.34.0, the last release with a study,
before the tag. The 7.34.15 side is the commit `717c5d88f` of `main`, the
code of the release before its version commit. The study ran 10 rounds, each
binary pinned to one CPU. The load average was 1.1 to 2 in most rounds. Round
1 began at 3.1, and round 8 ended at 4.3. The study keeps every round, because
it measured again each figure outside its noise with the machine at rest. Each
side has the linux-ext-libs of its release: 1.34 for 7.34.0 and 1.37 for
7.34.15. The two versions pin the same commits of every library that a yuno
links. They differ only in the web servers. The benchmarks that are new in
7.34.0 ran too, built from their 7.34.0 source against the libraries of each
release.

```{figure} ./_static/perf/perf_change_7.34.15.svg
:alt: The change of the time one operation takes, 7.34.15 against 7.34.0. 79 of the 82 figures are inside their noise. Three figures of perf_micro left it, on functions of helpers.c whose source did not change: the read of an ISO date is 2.25% slower, the read of a day with a time zone 3.56% faster, and the mask of a small json 2.25% faster.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.34.15.svg
:alt: Operations per second on one core in 7.34.15: 432,588 appends, 352,570 appends with a live reader, 630,520 records read, 449,940 records read page by page, 141,648 event loop echoes, 92,659 with an append, 61,707 TCP echoes, 45,884 with an append, 44,238 TLS echoes, 35,439 with an append, 11,150 BFF logins, 27,486 inter-yuno event round trips, 44,293 MQTT QoS 0 round trips and 72,800 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

79 of the 82 figures are inside their noise. Three figures of `perf_micro` are
outside it. The study measured `perf_micro` again, with 10 more rounds and a
load average of 0.8 to 1.0. Each figure below pools the 20 rounds. Each change
is in the unit of its figure: a time goes down when it is faster.

| Figure | Change | Rounds | t | Appears with | Verdict |
|--------|--------|--------|---|--------------|---------|
| Read "2026-10-01T10:00:00Z" (`perf_micro`) | +2.25% | 20 | 3.61 | 7.34.4, `b8490cadf` | Slower, the compiler |
| Read "2026-10-01", TZ set (`perf_micro`) | -3.56% | 20 | -6.55 | 7.34.4, `b8490cadf` | Faster, not claimed |
| `json_mask_secrets()`: small dict (`perf_micro`) | -2.25% | 20 | -6.26 | 7.34.4, `b8490cadf` | Faster, not claimed |

The three are functions of `helpers.c` whose source did not change. From
7.34.0 to 7.34.15, the one change of `helpers.c` is a new function,
`yuneta_getgrgid()`, in the commit `b8490cadf` of 7.34.4. With it, gcc
compiled the file into other instructions for these paths too (`objdiff.py`).
`perf_micro` links no other object that changed: the objects of `C_TASK` and
`C_TASK_MANAGER` are not in its binary. So 7.34.1 to 7.34.3 have the machine
code of 7.34.0 here, and 7.34.4 to 7.34.15 have that of 7.34.15. The
objects locate the change, and no run of the releases in between was needed.

The read of an ISO date takes 2 ns more, 90.5 ns. It is not the price of a
fix. It is what gcc does with an unrelated function in the same file, and the
release ships it as it is. In the 7.34.0 study, the same figure was 2.2% faster
for the same kind of cause. The two faster figures are not claimed.

`perf_mqtt_churn` has its first A/B: 36.7 MQTT connections per second against
36.9, -0.5% (t = -0.33), inside its noise. Most of its time is the disk. The
other benchmarks that are new in 7.34.0 are inside their noise too: the
timers, the queue gate, the creates in a `rowid` topic and the keys of a
store.

The A/B measured 7.34.0 again at 423,030 appends per second, against 412,070
in its own study, and at 141.8 K event loop echoes, against 151.9 K. So read
the change of a figure in the A/B, not between two columns of the trend table.

The yunos are 51 to 59 KB larger (stripped), 0.5%, because every yuno
registers `C_TASK_MANAGER`.

## 7.34.0 against 7.33.0

7.34.0 brings in the audit of 7.33.0. The audit found security defects and slow
paths. Its fixes change 66 files of C outside the tests and the benchmarks:
9,683 lines added and 1,060 removed. 39 objects of the SDK have other machine
code, and 65 have the same. This release has a report page:
[7.34.0.html](https://github.com/artgins/yunetas/blob/7.34.0/performance/reports/7.34.0.html) ([view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.34.0/performance/reports/7.34.0.html)).

The study measures 7.34.0 against 7.33.0 before the tag. The 7.34.0 side is
the commit `c1f7d01a4` of `main`, the code of the release before its version
commit. The study ran 10 rounds, each binary pinned to one CPU. The first two
rounds ran while the SPAs of the applications were deployed, with a load
average of 2 to 3, so every figure leaves them out. Each side has the
linux-ext-libs of its release: 1.32 for 7.33.0 and 1.34 for 7.34.0. The two
versions build the same libraries. Each archive that a benchmark links is the
same, byte for byte, except the build date of OpenSSL.

```{figure} ./_static/perf/perf_change_7.34.0.svg
:alt: The change of the time one operation takes, 7.34.0 against 7.33.0. 54 of the 81 figures are inside their noise. MQTT QoS 0 round trips are 21% faster and inter-yuno events 9% faster. The reads of timeranger2 take 4% to 12% less time. A timer armed among 10 000 takes 13 to 97 times less time, and a message through C_QIOGATE 24% to 29% less. Six figures are 1% to 4% slower: the open of a filtered iterator (+4%), a tm query (+3%), the appends of timeranger2 (-2.8% per second), the TLS echo with an append (-1.9% per second) and the parse of an HTTP request (+1.2%).
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.34.0.svg
:alt: Operations per second on one core in 7.34.0: 412,070 appends, 335,919 appends with a live reader, 604,868 records read, 434,982 records read page by page, 151,880 event loop echoes, 99,520 with an append, 65,037 TCP echoes, 48,711 with an append, 46,471 TLS echoes, 35,915 with an append, 12,157 BFF logins, 30,149 inter-yuno event round trips, 45,524 MQTT QoS 0 round trips and 75,091 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

54 of the 81 figures are inside their noise. The study measured again each
benchmark with a figure outside its noise, with 10 more rounds
(`perf_timeranger2` twice). Each figure below pools every run. The study then
ran each figure that got slower against the commits of the cycle on its path,
in one rotation of 10 rounds. For timeranger2 these are the five commits that
change `timeranger2.c`. For the TLS echo and the HTTP parse, seven points of
the cycle. Each change is in the unit of its figure: a rate goes up when it is
faster, and a time goes down.

| Figure | Change | Rounds | t | Appears with | Verdict |
|--------|--------|--------|---|--------------|---------|
| Appends per second (`test_topic_pkey_integer`) | -2.76% | 28 | -2.40 | `1779bd943` | Slower, placement |
| Records read per second (iterator with a callback) (`test_topic_pkey_integer_iterator2`) | +12.65% | 28 | 10.30 | `75de7297b` | Faster |
| Records read per second, page by page (`test_topic_pkey_integer_iterator5`) | +10.02% | 28 | 9.66 | `75de7297b` | Faster |
| Query one minute by tm (`perf_timeranger2`) | +3.01% | 38 | 3.23 | No single commit | Slower |
| Link or unlink two nodes (`perf_tr_treedb`) | -4.08% | 18 | -8.39 | Not bisected | Faster, not claimed |
| TLS echo + one timeranger2 append per message (OpenSSL) (`perf_tcps_test5`) | -1.91% | 18 | -5.13 | No single commit | Slower, placement |
| A page of 1 row, as a replica (`perf_timeranger2`) | -5.81% | 28 | -6.34 | `75de7297b` | Faster |
| A page of 1 row of a filtered iterator, as a replica (`perf_timeranger2`) | -4.25% | 28 | -3.87 | `75de7297b` | Faster |
| Open and close a filtered iterator, as a replica (`perf_timeranger2`) | +3.88% | 38 | 6.00 | `75de7297b` | Slower |
| A page of 100 rows, as a replica (`perf_timeranger2`) | -11.12% | 28 | -12.48 | `75de7297b` | Faster |
| A page of 1 row, as the master (`perf_timeranger2`) | -5.11% | 38 | -7.41 | `75de7297b` | Faster |
| A page of 1 row of a filtered iterator, as the master (`perf_timeranger2`) | -6.06% | 28 | -6.55 | `75de7297b` | Faster |
| Open and close a filtered iterator, as the master (`perf_timeranger2`) | +4.27% | 38 | 4.40 | `75de7297b` | Slower |
| A page of 100 rows, as the master (`perf_timeranger2`) | -12.44% | 38 | -16.67 | `75de7297b` | Faster |
| Inter-yuno event round trips (websocket) (`perf_ievent`) | +8.68% | 18 | 12.98 | Not bisected | Faster |
| MQTT QoS 0 publications through the broker (`perf_mqtt`) | +21.15% | 18 | 17.16 | Not bisected | Faster |
| Parse one request of 10 headers (one read) (`perf_micro`) | +1.22% | 18 | 4.45 | `75de7297b` | Slower |
| Read "2026-10-01", TZ set (`perf_micro`) | -1.76% | 18 | -4.41 | Not bisected | Faster, not claimed |
| Read "2026-10-01T10:00:00Z" (`perf_micro`) | -2.21% | 18 | -3.90 | Not bisected | Faster, not claimed |
| gmtime2timezone() with a zone name (`perf_micro`) | -1.74% | 18 | -4.32 | Not bisected | Faster, not claimed |

The reads of timeranger2 are faster from the commit `75de7297b`. A read asks
for the size of its file once for a run of records, not for each record. The
read phase of `perf_timeranger2` makes 136 calls of `fstat()` instead of
140,014. A page of 100 rows takes 11% to 12% less time, and a test reads 10%
to 13% more records per second.

The messages are faster because they do less work. For its 100,000 round
trips, `perf_mqtt` runs 25.6% fewer instructions and `perf_ievent` 7.2% fewer.
The count is from `perf stat`, user space, 3 runs of each side. In MQTT,
`C_PROT_MQTT2` arms its payload timer only for a packet that does not come
whole. Both paths gain from three changes of `gobj-c`. An attribute is read
with one lookup. A timer is armed without a walk of the list of the yuno. A
publication to a remote subscriber copies only the top level of its routing.

Six figures are slower, by 1% to 4%. None of them is the price of a fix:

- The open of a filtered iterator takes 0.4 µs more (+4%). It appears with
  `75de7297b`, the commit of the read gains. With that commit the read phase
  runs about 7% fewer instructions, and no function of the open stands out in
  a profile. A client opens an iterator once, and then reads its pages.
- The parse of an HTTP request takes 20 ns more (+1.2%). It also appears with
  `75de7297b`, which changes neither `ghttp_parser.c` nor llhttp. The parse in
  pieces of 16 bytes is inside its noise.
- `test_topic_pkey_integer` makes 1.4% to 2.8% fewer appends per second. It
  appears with `1779bd943`. Of the code that the test links, that commit
  changes only a function that an append does not call: code placement.
- The TLS echo with an append is 1.9% slower. Between the points of the cycle
  it moves by up to 1.7% either way, with no direction: code placement.
- A tm query of one minute takes 3% more time, 0.4 ms of 13.5 ms. No point of
  the cycle carries it alone.

A treedb link is 4% faster, and three reads of a date are 1.7% to 2.2% faster.
The study does not claim them. The functions of dates have the same source in
both releases, and the link was not located.

The audit added benchmarks for the paths that it changed. The study built them
from their 7.34.0 source against the libraries of each release, and ran them
for 10 rounds. `perf_mqtt_churn` has no figure. Its client needs the close
after a DISCONNECT that 7.34.0 adds, and on 7.33.0 each connection waits for
its timeout of 3 s.

| Figure | 7.33.0 | 7.34.0 | Change |
|--------|--------|--------|--------|
| Arm and disarm a timer, 10 000 armed: the newest (`perf_c_timer`) | 132,420 ns | 1,360 ns | 97 times less time |
| Arm and disarm a timer, 10 000 armed: the oldest (`perf_c_timer`) | 99,505 ns | 4,429 ns | 22 times less time |
| Arm and disarm a timer, 10 000 armed: one at random (`perf_c_timer`) | 122,611 ns | 9,256 ns | 13 times less time |
| A message queued, sent and acked, one at a time (`perf_qiogate`) | 20.06 µs | 15.16 µs | -24.4% |
| A message queued, sent and acked, acks by 100 (`perf_qiogate`) | 20.05 µs | 14.31 µs | -28.7% |
| Create a node whose id the treedb gives (`perf_tr_treedb`) | 108.09 µs | 89.57 µs | -17.1% |
| List with a filter of a text column (per node looked at) (`perf_tr_treedb_read`) | 0.55 µs | 0.40 µs | -26.6% |
| List with a filter of one column, 7.34.0 source (per node looked at) (`perf_tr_treedb_read`) | 0.31 µs | 0.28 µs | -8.3%, noise |
| First append of a key, 4 000 keys (`perf_timeranger2`) | 49.16 µs | 49.25 µs | +0.2%, noise |
| First load of a list over 4 000 keys (per key) (`perf_timeranger2`) | 22.31 µs | 22.75 µs | +1.9%, noise |
| Load of a list over 4 000 keys again (per key) (`perf_timeranger2`) | 8.69 µs | 8.95 µs | +2.9%, noise |
| One more append to each of 4 000 keys (`perf_timeranger2`) | 12.29 µs | 12.40 µs | +0.9%, noise |

A `C_TIMER` is a subscription to an event of the yuno. Up to 7.33.0, the arm
or the disarm of a timer walked the list of the yuno, one entry for each
armed timer. With 10,000 timers armed, as on a server of 10,000 connections,
one arm and one disarm took 99 µs to 132 µs. Now they take 1.4 µs to 9.3 µs.
The keys phase of `perf_timeranger2` is inside its noise. So below the ceiling
of descriptors, the count of the files costs no measurable time.

The A/B measured 7.33.0 again at 423,757 appends per second, against
433,412 in its own study. So read the change of a figure in the A/B, not
between two columns of the trend table.

The yunos are 63 to 88 KB larger (stripped), 0.6% to 0.8%. The MQTT broker
grows most.

## 7.33.0 against 7.32.3

7.33.0 closes a cycle of ten lite releases, 7.32.4 to 7.32.13, and none of
them has a study. Most of its C work is in three yunos: the control center,
`agent22` and `webstats`. No benchmark runs them. The SDK changes in three
places. llhttp, the HTTP parser, goes from 9.4.4 to 9.5.0. `gclass_create()`
refuses a gclass without a table of attributes. `C_IEVENT_SRV` logs a warning
of a peer as a warning (7.32.13). Only four objects of the SDK have other
machine code: `llhttp.c.o`, `llhttp_api.c.o`, `gobj.c.o` and
`c_ievent_srv.c.o`. In the last two, only `gclass_create()` and
`ac_remote_log()` have other instructions.

The study measures 7.33.0 against 7.32.3, the last release with a study,
before the tag. The 7.33.0 side is the commit `05cf59060` of `main`, the code
of the release before its version commit. The study ran 10 rounds, each
binary pinned to one CPU, with the machine at rest. Each side has the
linux-ext-libs of its release: 1.31 for 7.32.3 and 1.32 for 7.33.0. The two
versions differ only in openresty and nginx, which are separate programs.
Each archive that a benchmark links is the same, byte for byte, except the
build date of OpenSSL. This release has no report page. Its figures are here
and in its `.json`.

```{figure} ./_static/perf/perf_change_7.33.0.svg
:alt: The change of the time one operation takes, 7.33.0 against 7.32.3. 58 of the 69 figures are inside their noise. Three are slower because of llhttp 9.5.0: the parse of an HTTP request (+1.7%), the parse in pieces (+1.7%) and the HTTP round trip (+0.9% of time). Three are slower and five are faster by code placement, located by tag: the inter-yuno events (+2.1% of time) and the TLS echo (+1.2%) with 7.32.13, and a date read with TZ set (+1.4%) with llhttp 9.5.0.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.33.0.svg
:alt: Operations per second on one core in 7.33.0: 433,412 appends, 356,015 appends with a live reader, 564,740 records read, 410,746 records read page by page, 153,529 event loop echoes, 101,321 with an append, 65,136 TCP echoes, 49,104 with an append, 46,925 TLS echoes, 37,359 with an append, 12,237 BFF logins, 28,394 inter-yuno event round trips, 38,341 MQTT QoS 0 round trips and 74,486 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

58 of the 69 figures are inside their noise. Eleven figures left their noise
in the first 10 rounds. The study measured their eight benchmarks again, with
10 more rounds. The same rotation also ran two builds between the releases:
the tag 7.32.13 and the commit `ca340d57e` (llhttp 9.5.0). The tags 7.32.4 to
7.32.12 need no build of their own. The study built 7.32.12, and each object
of its SDK has the machine code of 7.32.3. Each change is in the unit of its
figure: a rate goes up when it is faster, and a time goes down.

| Figure | First 10 rounds | 10 more rounds | The 20 together | Appears with | Verdict |
|--------|-----------------|----------------|-----------------|--------------|---------|
| Parse an HTTP request in pieces of 16 bytes (`perf_micro`) | +1.69% (t = 10.02) | +1.78% (t = 8.24) | +1.73% (t = 12.98) | `ca340d57e` | Slower, the price of llhttp 9.5.0 |
| Parse an HTTP request (`perf_micro`) | +1.67% (t = 7.43) | +0.59% (t = 0.80) | +1.13% (t = 2.83) | `ca340d57e` | Slower, the price of llhttp 9.5.0 |
| HTTP round trips per second (`perf_http`) | -0.84% (t = -5.27) | -0.95% (t = -4.08) | -0.89% (t = -6.14) | `ca340d57e` | Slower, the price of llhttp 9.5.0 |
| Inter-yuno event round trips per second (`perf_ievent`) | -2.05% (t = -12.70) | -2.18% (t = -10.82) | -2.11% (t = -16.75) | 7.32.13 | Slower, placement |
| TLS echo, round trips per second (`perf_tcps_test4`) | -1.22% (t = -4.34) | -1.48% (t = -5.99) | -1.35% (t = -6.85) | 7.32.13 | Slower, placement |
| Read "2026-10-01" with TZ set (`perf_micro`) | +1.41% (t = 6.66) | +1.35% (t = 3.97) | +1.38% (t = 7.02) | `ca340d57e` | Slower, placement |
| TLS echo with an append per message (`perf_tcps_test5`) | +1.35% (t = 7.95) | +1.38% (t = 13.41) | +1.37% (t = 13.14) | 7.32.13 and `ca340d57e` | Faster, placement |
| OAuth2 BFF logins per second (`perf_auth_bff`) | +0.83% (t = 4.35) | +1.20% (t = 4.61) | +1.02% (t = 5.66) | No single step | Faster, placement |
| MQTT QoS 0 round trips per second (`perf_mqtt`) | +0.94% (t = 4.39) | +0.46% (t = 2.25) | +0.70% (t = 4.68) | No single step | Faster, placement |
| Read "2026-10-01" with TZ unset (`perf_micro`) | -1.71% (t = -6.72) | -1.72% (t = -4.70) | -1.71% (t = -7.88) | `ca340d57e` | Faster, placement |
| Mask the secrets of a small dict (`perf_micro`) | -1.43% (t = -7.94) | -1.44% (t = -6.87) | -1.44% (t = -10.33) | `ca340d57e` | Faster, placement |

Three figures pay for llhttp 9.5.0. They are slower from the commit
`ca340d57e`, and the parser in that commit has other instructions. The study
also measured the parser alone, as `ghttp_parser.c` uses it. That is every
callback that it sets, its two lenient flags and the compiler flags of
`gobj-c`. On the
request of `perf_micro`, 9.5.0 takes 298.1 ns instead of 288.9 ns (+3.2%). In
pieces of 16 bytes it takes 442.8 ns instead of 421.4 ns (+5.1%). The
callbacks make the difference. With only an `on_header_value` callback, as in
the benchmark of the llhttp update, 9.5.0 is 7% faster. A full HTTP round trip
pays about 0.12 us of 13.3 us. The upgrade buys the three fixes of the parser
that reach Yuneta. They are chunked with a tab, `Connection: close` followed
by white space, and an HTTP/0.9 line that ends with a bare LF.

The parse of a request in one read is under t = 3 for the 20 rounds together.
Two rounds of 7.32.3 in the second run were disturbed: 1692 and 1750 ns,
against 1628 to 1653 ns in the other 18 rounds. The medians of the 20 rounds
are 1636 and 1665 ns (+1.7%), so the study counts it with the other two.

The other eight moves are code placement: the linker puts the same code at
other addresses. Their own code has the same instructions in both releases.
The inter-yuno events and the TLS echo got slower with 7.32.13. That release
changes the instructions of one function of the SDK, `ac_remote_log()` of
`C_IEVENT_SRV`, and no benchmark calls it. Each function after it in the
binary moves. A date read with TZ set got slower with `ca340d57e`. Its code
did not change, but it is in the same archive as llhttp, and the parser
changed size. No guarantee pays for these three. Five figures are faster for
the same reason, and the study does not claim them as gains.

The A/B measured 7.32.3 again, eight days after its own study, on the same
binaries. Some figures of 7.32.3 moved between the two runs. It made 64,614
TCP round trips per second against 61,432, and it opened 40 treedbs in
0.261 s against 0.321 s. So the column of 7.33.0 in the trend table is higher
than the column of 7.32.3 on those figures. The A/B says that the code did not
cause it.

The yunos are 0 to 9,856 bytes larger (stripped), less than 0.1%. The control
center grows most.

## 7.32.3 against 7.32.0

7.32.3 sends the answer of an IdP command to the connection that asked, or to
nobody. `C_CHANNEL` counts its connections, and `C_IDP_KEYCLOAK` drops an
answer whose channel closed or holds another connection. It is the only C
change: `c_channel.c.o` and `c_idp_keycloak.c.o` are the only objects of the
SDK with other machine code. 7.32.1 and 7.32.2 changed no C of the libraries
or the yunos (a test of timeranger2, and the `ylabel` command), so the study
covers them. Measured against 7.32.0, the last release with a study, before
the tag. The 7.32.3 side is its version commit `a0aa4d8b2`. The study ran 10
rounds, each binary pinned to one CPU, with the machine at rest, and
linux-ext-libs 1.31 on both sides. This release has no report page. Its
figures are here and in its `.json`.

```{figure} ./_static/perf/perf_change_7.32.3.svg
:alt: The change of the time one operation takes, 7.32.3 against 7.32.0. All 69 figures inside their noise: the two that left it in the first ten rounds, both faster (the mask of a request text and of a text of 1 MB), were measured again and are inside it.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds: every figure of this release.
```

```{figure} ./_static/perf/perf_throughput_7.32.3.svg
:alt: Operations per second on one core in 7.32.3: 423,246 appends, 346,967 appends with a live reader, 536,177 records read, 402,116 records read page by page, 146,845 event loop echoes, 98,183 with an append, 61,432 TCP echoes, 46,448 with an append, 45,699 TLS echoes, 35,631 with an append, 11,561 BFF logins, 27,938 inter-yuno event round trips, 36,570 MQTT QoS 0 round trips and 72,404 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price, and no gain to claim. Two figures left their noise in the first ten
rounds, both faster, and were measured again with ten more rounds of their
benchmark:

| Figure | First 10 rounds | 10 more rounds | The 20 together | Why |
|--------|-----------------|----------------|-----------------|-----|
| Mask the secrets of a request text (`perf_micro`) | -0.69% (t = -4.35) | -0.23% (t = -0.50) | -0.46% (t = -1.73) | Code that did not change. Placement. |
| Mask the secrets of a text of 1 MB (`perf_micro`) | -0.83% (t = -3.32) | +0.35% (t = 0.27) | -0.24% (t = -0.35) | Code that did not change. Placement. |

The secrets mask runs in `gobj-c`, whose machine code is the same in both
releases. Three figures of the `rkey` phase of `perf_timeranger2`, new in
7.32.0, have their first A/B here, all inside their noise: an append with a
live list and no `rkey` -0.41% (t = -0.45), with a cheap `rkey` -1.25% (t = -0.90), and with a costly
`rkey` +0.17% (t = 0.09).

The A/B measured 7.32.0 again, three days after its own study, on the same
binaries. A few figures of 7.32.0 itself moved between the two runs: 62,756
TCP round trips per second against 64,537, and 0.333 s against 0.270 s for the
open of 40 treedbs (wall time, with the disk). So the column of 7.32.3 in the
trend table is lower than the column of 7.32.0 on those figures, and the A/B
says that the code did not cause it.

## 7.32.0 against 7.31.1

7.32.0 closes a cycle of 28 lite releases (7.31.2 to 7.31.29), and none of
them has a study. It also adds its own hardening. A regex that a peer sends to
a store has a time bound. The filters of `list-agents` are bounded PCRE2
patterns. `help` takes linear time. The BFF no longer gives one browser the
session of another. Over 7.31.1 this is 232 commits, with 19,323 lines added
and 1,166 removed in `.c` and `.h`.

The study measures 7.32.0 against 7.31.1, the last release with a study,
before the tag. The 7.32.0 side is the version commit `318204992`. The release
commit after it changes no `.c` file. The study ran 10 rounds, each binary
pinned to one CPU, with the machine at rest. Each side has the linux-ext-libs
of its release: 1.28 for 7.31.1 and 1.31 for 7.32.0. This release has a page:
[7.32.0.html](https://github.com/artgins/yunetas/blob/7.32.0/performance/reports/7.32.0.html)
([rendered](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.32.0/performance/reports/7.32.0.html)).

```{figure} ./_static/perf/perf_change_7.32.0.svg
:alt: The change of the time one operation takes, 7.32.0 against 7.31.1. 61 of the 66 figures are inside their noise. The TCP echo, the TLS echo and the MQTT round trip are faster. A treedb link or unlink (+2.7%) and the BFF login (+2.0% of time) are slower, both located by release.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds, blue is faster, red is slower.
```

```{figure} ./_static/perf/perf_throughput_7.32.0.svg
:alt: Operations per second on one core in 7.32.0: 433,087 appends, 355,398 appends with a live reader, 558,643 records read, 407,707 records read page by page, 151,876 event loop echoes, 100,669 with an append, 64,537 TCP echoes, 48,009 with an append, 46,987 TLS echoes, 36,183 with an append, 11,983 BFF logins, 28,317 inter-yuno event round trips, 37,536 MQTT QoS 0 round trips and 75,028 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

61 of the 66 figures are inside their noise. Eight figures left their noise in
the first 10 rounds. The study measured their six benchmarks again, with 10
more rounds. Each change is in the unit of its figure: a rate goes up when it
is faster, and a time goes down.

| Figure | First 10 rounds | 10 more rounds | The 20 together | Verdict |
|--------|-----------------|----------------|-----------------|---------|
| treedb: link or unlink two nodes (`perf_tr_treedb`) | +2.73% (t = 4.25) | +2.11% (t = 7.01) | +2.42% (t = 5.07) | Slower, located below |
| OAuth2 BFF logins per second (`perf_auth_bff`) | -1.92% (t = -3.35) | -2.38% (t = -8.00) | -2.15% (t = -4.01) | Slower, located below |
| TCP echo, round trips per second (`perf_tcp_test4`) | +3.89% (t = 10.44) | +4.54% (t = 28.23) | +4.22% (t = 9.22) | Faster, placement |
| TLS echo, round trips per second (`perf_tcps_test4`) | +2.23% (t = 4.70) | +2.15% (t = 9.45) | +2.19% (t = 4.79) | Faster, placement |
| MQTT QoS 0 round trips per second (`perf_mqtt`) | +3.65% (t = 6.34) | +3.86% (t = 19.59) | +3.76% (t = 7.37) | Faster |
| 400 000 appends into 20 000 files (`perf_timeranger2`) | +1.48% (t = 4.47) | +1.23% (t = 4.50) | +1.36% (t = 2.92) | Noise |
| Open and close a filtered iterator, master (`perf_timeranger2`) | +2.24% (t = 3.36) | +1.38% (t = 1.52) | +1.81% (t = 3.17) | Noise |
| A page of 1 row, replica (`perf_timeranger2`) | -2.63% (t = -3.21) | -0.17% (t = -0.53) | -1.43% (t = -2.11) | Noise |

Two figures are slower in both runs, and the study located them by release.
Neither one does new work per operation. The source code of their paths is the
source code of 7.31.1. Each one also moves with commits that do not touch its
path. That is code generation and code placement (where the compiler and the
linker put the code). No guarantee pays for them.

A link or an unlink of two treedb nodes takes 0.1 us more, of 4.6 us. The lite
releases made it faster: 7.31.29 is 2.1% faster than 7.31.1. The loss is in the
commits of 7.32.0, but no single commit holds it. Against 7.31.29, `60aac358a`
is 2.1% slower, `7b4bf8726` 2.9%, `7de398cfb` 5.6% and the version commit 3.3%.
The source of `append_content()` in timeranger2 did not change, but its machine
code did. The function inlines `list_wants_key()`, which now calls
`list_judge_key()` (the kept verdicts of an `rkey`). For a list with no
`rkey`, `list_judge_key()` does the same two lookups that 7.31.1 did.

A BFF login takes 1.7 us more, of 82 us. No release holds the loss. Against
7.31.1, 7.31.6 (failover between IdPs) is 1.5% faster, 7.31.14 is at the same
level, 7.31.24 is 0.8% slower and 7.31.29 is 1.4% slower. The commits of 7.32.0
that change the BFF measure 0.1% faster than 7.31.29. Later commits, none of
them in the BFF, put it 1.4% below 7.31.29. 7.31.1 built with the external
libraries of 7.32.0 measures the same as 7.31.1.

The study does not claim the TCP and TLS echoes as gains of the code. No code on
their path changed. The commits of 7.32.0, none of them on that path, move the
TCP echo between 2.1% and 0.4% below 7.31.29. About 1% of the MQTT gain comes
from 7.32.0 (t = 4.6): `C_PROT_MQTT2` asks the broker about a PUBLISH only when
its `enable_acl` is on. The rest came with the lite releases.

The appends of `build_appends` were slower in each run, by 1.2% to 1.5%. The 20
rounds together are inside their noise, because the machine moved between the
two runs. No release holds the change: 7.31.24 is 0.7% slower than 7.31.1, and
7.32.0 is 1.1% slower.

One price is paid on purpose, and these benchmarks do not see it. On a
follower, each record checks the lists that its callbacks closed. The
CHANGELOG measured it against 7.31.29. 1000 appends read by a follower take
14.9 ms instead of 12.8 with 100 memory lists (+16%). With 1000 lists they take
86.2 ms instead of 79.2 (+9%). With 8 disk feeds of 1000 lists they take
48.8 ms instead of 44.2 (+10%). With 10000 lists they take 2329 ms instead of
2635, which is faster. The price buys a follower whose callbacks can open and
close lists and leave the batch whole.

`perf_timeranger2` has a new phase, `rkey`. An `rkey` is a regular expression
(PCRE2) that selects the keys of a topic. 7.31.1 has no such phase, so its five
figures are new and have no A/B:

| Case | 7.32.0 | What it measures |
|------|--------|------------------|
| `append_rt_no_rkey` | 2.91 us | An append while a live list with no `rkey` is open. |
| `append_rt_rkey` | 2.45 us | The same with a cheap `rkey`. The verdict of each key is kept. |
| `append_rt_rkey_costly` | 3.84 us | An append of a known key with a costly `rkey` (11.5 ms in 7.31.29). |
| `first_append_rt_rkey_unanchored` | 2.39 ms | The first append of a new key with the worst `rkey`. Each key is given up at its budget (158 ms in 7.31.29). |
| `load_rt_rkey_unanchored` | 2.00 s | The load of a live list of 3000 keys with that `rkey`. The 2 s budget refuses it (60.6 s in 7.31.29). |

The last two runs gave up or were refused, as designed: their time is the
bound, not a speed. The CHANGELOG gives the 7.31.29 figures, measured with
this phase against 7.31.29.

The yunos are 41 to 84 KB larger (stripped), 0.4% to 0.8%. The control center
grows most (84 KB).

## 7.31.1 against 7.31.0

7.31.1 takes llhttp 9.4.4, the HTTP parser vendored in gobj-c: in the relaxed
header-value mode, a header value goes back to the fast scanner after a byte
that only that mode accepts (nodejs/llhttp#882). No yuno runs that code:
`ghttp_parser.c` sets `LENIENT_HEADERS`, not `LENIENT_HEADER_VALUE_RELAXED`.
It is the only C change, and `llhttp.c.o` is the only object of the SDK with
other machine code. The stripped binaries keep the size of 7.31.0. Measured
against 7.31.0, the last release with a study, before the tag (main at
`3c53c9075`, and the release commit after it changes no `.c` file): 10 rounds,
each binary pinned to one CPU, the machine at rest. The same 66 figures as
7.31.0, its figures here and in its `.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.31.1.svg
:alt: The change of the time one operation takes, 7.31.1 against 7.31.0. All 66 figures inside their noise: the two that left it in the first ten rounds, both faster (the C_TREEDB open of a newer literal and the parse of a 1 MB header), were measured again and are inside it.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds: every figure of this release.
```

```{figure} ./_static/perf/perf_throughput_7.31.1.svg
:alt: Operations per second on one core in 7.31.1: 428,805 appends, 347,796 appends with a live reader, 562,754 records read, 406,467 records read page by page, 146,266 event loop echoes, 97,034 with an append, 63,330 TCP echoes, 47,531 with an append, 45,998 TLS echoes, 36,212 with an append, 11,687 BFF logins, 26,721 inter-yuno event round trips, 36,500 MQTT QoS 0 round trips and 74,718 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price, and no gain to claim. Two figures left their noise in the first ten
rounds, both faster, and were measured again with ten more rounds of their two
benchmarks:

| Figure | First 10 rounds | 10 more rounds | The 20 together | Why |
|--------|-----------------|----------------|-----------------|-----|
| C_TREEDB: open a newer literal (`perf_c_treedb`) | -6.12% (t = -3.27) | +1.59% (t = 0.69) | -2.32% (t = -1.48) | Code that did not change: C_TREEDB runs none of llhttp. Placement. |
| Parse a request header of 1 MB (`perf_micro`) | -2.0% (t = -3.02) | -0.62% (t = -0.47) | -1.32% (t = -1.79) | Inside its noise. |

The two request parsers, on the code that did change, measured about 1%
faster in both runs (a whole request -0.81%, t = -1.49, and a request in
pieces -1.08%, t = -2.01, over the 20 rounds): inside their noise, too little
to claim. The HTTP round trips through `C_PROT_HTTP_SR` moved -0.9%
(t = -0.53).

## 7.31.0 against 7.30.0

7.31.0 closes a cycle of 26 releases (7.30.1 to 7.30.26, none with a study)
and 18 rounds of review: 64,908 lines added and 12,757 removed in `.c` and
`.h` over 7.30.0. The agent, the control center, the MQTT broker and gates,
the transports and the inter-yuno events were hardened against peers that lie,
flood or do not read. Consoles got flow control. The deprecated `C_PROT_MQTT`
was removed. Measured against 7.30.0, the last release with a study, before
the tag (main at `22199d4b8`, and the commits after it change only the control
center, ycli and ycommand, on no measured path): 10 rounds, each binary pinned
to one CPU, with a load average of 1 to 2. This release has a page:
[7.31.0.html](https://github.com/artgins/yunetas/blob/7.31.0/performance/reports/7.31.0.html)
([rendered](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.31.0/performance/reports/7.31.0.html)).

```{figure} ./_static/perf/perf_change_7.31.0.svg
:alt: The change of the time one operation takes, 7.31.0 against 7.30.0. All 66 figures inside their noise (|t| below 3): appends, reads, treedb, TCP, TLS, HTTP, MQTT, the BFF login and the inter-yuno events.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds: every figure of this release.
```

```{figure} ./_static/perf/perf_throughput_7.31.0.svg
:alt: Operations per second on one core in 7.31.0: 411,868 appends, 333,486 appends with a live reader, 531,191 records read, 395,506 records read page by page, 141,959 event loop echoes, 94,504 with an append, 61,380 TCP echoes, 46,168 with an append, 44,687 TLS echoes, 35,499 with an append, 11,764 BFF logins, 26,993 inter-yuno event round trips, 34,843 MQTT QoS 0 round trips and 68,016 HTTP round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No figure is slower outside its noise, so there is no price to name. The
seven figures that moved outside their noise in a first study of this cycle
(main at `d79453323`, one day earlier), all of them by placement, are inside it
now. The rounds of this study are noisier than those of 7.30.0 (the machine
ran other work between them, under the same lock), and the absolute figures
moved with the machine, not with the code: the same binary of 7.30.0 measured
418,900 appends per second and 61,320 TCP round trips per second in this A/B,
against 430,594 and 64,160 in its own report. Read a move of the trend against
the A/B of its report. The yunos are 63 to 117 KB larger (stripped), 0.5 to
1.1%. The control center and the agent grow most (116 and 98 KB).

## 7.30.0 against 7.29.3

7.30.0 is a large release: 45,495 lines added and 4,068 removed in `.c` and
`.h` over 7.29.3. HTTP gets
a parser in linear time with limits, and a server that holds what a peer
pipelines instead of cutting it. The auth BFF serves a session only to its
`Origin`. A path that does not fit is never used cut. The date reader is
rewritten by its rules. Measured against 7.29.3, the last release with a
study, before the tag, with no release between them: 10 rounds, each binary
pinned to one CPU, on the machine at rest. This release has a page:
[7.30.0.html](https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.30.0.html)
([rendered](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.30.0/performance/reports/7.30.0.html)).

```{figure} ./_static/perf/perf_change_7.30.0.svg
:alt: The change of the time one operation takes, 7.30.0 against 7.29.3. Two prices on the benchmarks, the BFF login -8.2% and the HTTP round trip -5.1%; 39 of the other 49 inside their noise, and 10 that move by 0.8 to 4.1%, five each way, with the same instructions within 0.7%. An HTTP header of 7.8 MB takes 603 times less time.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds. The date text with `TZ` unset and the
conversion to a named zone are not in this chart: see the table of prices.
```

```{figure} ./_static/perf/perf_throughput_7.30.0.svg
:alt: Operations per second on one core in 7.30.0: 430,594 appends, 349,368 appends with a live reader, 557,194 records read, 413,374 records read page by page, 148,868 event loop echoes, 98,876 with an append, 64,160 TCP echoes, 47,236 with an append, 47,291 TLS echoes, 36,939 with an append, 12,039 BFF logins, 27,530 inter-yuno event round trips and 36,697 MQTT QoS 0 round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

The prices, each one the cost of a fix:

| Figure | 7.29.3 | 7.30.0 | Change | What it buys |
|--------|--------|--------|--------|--------------|
| BFF login (`perf_auth_bff`) | 13,116/s | 12,039/s | +6.8 us per login, -8.2% (t = -14.2) | A server that holds a pipeline, a head with limits, a session served only to its `Origin`, tokens checked, a form to the IdP that is encoded. |
| HTTP round trip through `C_PROT_HTTP_SR` | 75,918/s | 72,012/s | +0.72 us, -5.1% (t = -8.8) | `C_PROT_HTTP_SR` reads `cur_tx_queue` of the transport by name at each request and answer (0.35 us), and the head of the message goes through gbuffers with a limit (0.14 us). |
| Parse a request of 10 headers, one read | 1371 ns | 1516 ns | +145 ns | Each header stored once, when its value ends. In pieces of 16 bytes the same request goes from 2775 to 1857 ns. |
| Date text in the local zone, `TZ` unset | 167 ns | 745 ns | one `stat()` of `/etc/localtime` per text, about 0.5 us | A text is read in the zone of now. Nothing with `TZ` set: 168 to 141 ns. `TZ=:/etc/localtime` takes it away, and with it the sight of a change of that file. |
| `gmtime2timezone()` with a named zone | 1.95 us | 4.03 us | seven more system calls, +2.08 us | `is_zone_file()`: open, fstat, four preads and a close. A file that is no zone, a FIFO or a cut TZif never reaches libc. The same with `"UTC"`: 7.20 to 9.20 us. |

The gains that the release set out to get:

| Figure | 7.29.3 | 7.30.0 |
|--------|--------|--------|
| Parse a header of 1 MB, in reads of 4 KB | 66.0 ms | 3.2 ms |
| Parse a header of 7.8 MB, in reads of 4 KB | 5.34 s | 8.9 ms |
| A date text that says its zone | 147 ns | 91 ns |
| `"3 hours ago"` | 304 ns | 261 ns |

The time of a header in 7.29.3 grew with the square of its size, with the event
loop of the yuno held for every client. By default 7.30.0 refuses a head over
64 KB. The limit was raised for these two rows, to compare the same work. The
BFF login loses 6.8 us. 3.1 us are named above (1.4 the queue read by name, 1.2
the head, 0.5 the checks of the tokens and the form), and the rest is spread
over the profile, with no function above 0.3 us.

Ten figures moved outside their noise with no change of the code on their
path. Each was counted with `perf stat`:

| Figure | Change | User instructions | Cycles |
|--------|--------|-------------------|--------|
| Records read, iterator with a callback | -3.3% (t = -3.5) | +0.06% | +3.44%, with 21.6% more L1 instruction-cache misses |
| Appends with a live reader | +2.4% (t = 5.5) | +0.05% | -1.42% |
| TCP echo with an append | -1.7% (t = -11.4) | +0.03% | +1.64%, with 13% more branch misses |
| TLS echo | +1.6% (t = 10.1) | -0.69% | -2.18% |
| treedb save / link (one binary) | -4.1% / +2.2% of time | +0.21% | -0.65% |
| 400 000 / 600 000 appends (one binary) | +1.3% / +0.8% of time | +0.36% | +0.10% |
| A page of 1 row, master / replica (same binary) | -1.9% / -1.4% of time | +0.36% | +0.10% |

The same instructions and other cycles: placement. The figures that got faster
this way are not claimed. The 0.69% fewer instructions of the TLS echo are
spread over the profile, and no function explains them. The secret masking
did not change in this release: it moved 3 to 5% in `perf_micro`, by placement
too, and stays linear (11.7 ms per MB). It runs only with a trace on. The
yunos are 91 to 120 KB larger (stripped), 0.9 to 1.1%.

`perf_http` and `perf_micro` are drivers of this study, linked with the
libraries of each release. They are not in `performance/c/`, so the next
study has to write them again to compare these rows.

## 7.29.3 against 7.29.2

7.29.3 is the fixes of a review round and a Modbus master that answers every
request. In C: `build_path()` of gobj-c returns NULL and logs when the path
does not fit (every path of timeranger2 is assembled with it), the date
reader of gobj-c reads again four more forms, the ids of the lists of a treedb take
a long yuno name whole (`list_id_yuno()` of `tr_treedb`), and the archive of
retention (`archive_purged_files()`) and the old files of the rotatory check
the paths they build. The rest is in modules and yunos no benchmark runs
(Modbus, M-Bus, the agent, the controlcenter, `archive_keeper`, the cloners).
Of the library objects, only `helpers.c`, `rotatory.c`, `timeranger2.c` and
`tr_treedb.c` have other machine code. Measured against 7.29.2, the last
release with a study, before the tag. The same 47 figures as 7.29.2, 8
rounds, its figures here and in its `.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.29.3.svg
:alt: The change of the time one operation takes, 7.29.3 against 7.29.2, for 47 figures. No price: 46 inside their noise; the appends with a live reader, -3.7% of appends, are outside it in the rotation and inside it when measured again, on code that did not change.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds.
```

```{figure} ./_static/perf/perf_throughput_7.29.3.svg
:alt: Operations per second on one core in 7.29.3: 419,306 appends, 339,214 appends with a live reader, 569,927 records read, 409,285 records read page by page, 147,385 event loop echoes, 97,446 with an append, 61,740 TCP echoes, 46,990 with an append, 45,034 TLS echoes, 36,376 with an append, 13,053 BFF logins, 28,474 inter-yuno event round trips and 36,338 MQTT QoS 0 round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price. 46 of the 47 figures stay inside their noise, and no round is left
out. One figure moved outside its noise, on code that did not change:

| Figure | 7.29.2 | 7.29.3 | Change | Why |
|--------|--------|--------|--------|-----|
| Appends with a live reader (`test_topic_pkey_integer`) | 352,364 | 339,214 | -3.7% (t = -4.7) | Measured again: -1.82% (t = -2.3) with 7.29.2 and 7.29.3 alternated, 10 rounds, and -2.47% (t = -3.6) in a rotation of five builds, 10 rounds. The 7.29.3 binary relinked with the libraries of 7.29.2: +0.94%. Relinked with only one of them: +0.57% (gobj-c), -1.52% (timeranger2). Placement. |

The append path (`tranger2_append_record()`, `append_content()`, the
in-memory realtime lists) has the same machine code in both releases. Of
`timeranger2.c` only `purge_key_files()` changed, where
`archive_purged_files()` is inlined. Of `helpers.c` only `build_path()` (+52
instructions), the date reader and two functions no append runs changed. In
a run of the benchmark (360,000 appends) `build_path()` is called 82 times,
at the opens, and the date reader never. In the binary, 3,003 of the 3,237
functions moved, most by 1,536 or 64 bytes, and 21 of them, none on the
append path, to another 64-byte alignment. The appends without a reader, in
the same binary, measured -2.37% (t = -2.6), inside their noise. Measured
again, -0.74% and -0.89%, and +0.20% relinked with the libraries of 7.29.2.
The TCP echoes, slower by about 2% in 7.29.2 by placement, are 1.5% faster
here (t = 2.2 and 2.7), on the same machine code. The code is the same, so
the cause is where the code is placed, not what it does. The yunos are 0 to
4 KB larger (stripped).

## 7.29.2 against 7.29.0

7.29.2 is the fixes of a review round. In C: the permission check of
`C_AUTHZ` no longer takes roles from the client's kw, the date reader of
gobj-c reads again the forms it read before 7.28.5, a text append that a
realtime list cannot parse still reaches the lists after it
(`append_content()` of timeranger2), a treedb whose name is too long for the
ids of its lists is refused at the open, the websocket reads a short
`getrandom()` to its end, and `publish-stats` refuses a service name that no
service can have. The rest is in yunos and tools no benchmark runs (the
agent, the controlcenter, `archive_keeper`, M-Bus, the cloners). Measured
against 7.29.0, the last release with a study, before the tag. 7.29.1
changed no C of the libraries or yunos (a comment in `helpers.c` and a new
test). The same 47 figures as 7.29.0, 8 rounds, its figures here and in its
`.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.29.2.svg
:alt: The change of the time one operation takes, 7.29.2 against 7.29.0, for 47 figures. No price: 45 inside their noise; the TCP echo -1.5% and the TCP echo with an append -2.7% of round trips are outside it in the rotation and inside it when measured again, on code that did not change.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds.
```

```{figure} ./_static/perf/perf_throughput_7.29.2.svg
:alt: Operations per second on one core in 7.29.2: 429,111 appends, 350,966 appends with a live reader, 563,751 records read, 403,975 records read page by page, 147,096 event loop echoes, 96,903 with an append, 60,964 TCP echoes, 46,171 with an append, 44,387 TLS echoes, 36,002 with an append, 12,740 BFF logins, 27,836 inter-yuno event round trips and 36,246 MQTT QoS 0 round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price. 45 of the 47 figures stay inside their noise. Round 3 of the
rotation was slow on both builds at once (the appends 35% slower on both),
so it is left out and a ninth round takes its place. Two figures moved
outside their noise, both on code that did not change:

| Figure | 7.29.0 | 7.29.2 | Change | Why |
|--------|--------|--------|--------|-----|
| TCP echo (`perf_tcp_test4`) | 61,893 | 60,964 | -1.5% (t = -3.7) | Measured again: -1.69% (t = -2.0) with 7.29.0 and 7.29.2 alternated, 10 rounds, and -2.11% (t = -2.3) in a rotation of six builds, 10 rounds. The 7.29.2 binary relinked with the libraries of 7.29.0: +0.24%. Relinked with only one of them: -1.28% (root-linux), -2.50% (gobj-c), -1.37% (timeranger2). Placement. |
| TCP echo with an append (`perf_tcp_test5`) | 47,452 | 46,171 | -2.7% (t = -6.5) | Measured again: -0.98% (t = -0.5) and -2.82% (t = -2.4). Relinked with the libraries of 7.29.0: +0.36%. With only one of them: -2.51% (root-linux), -0.61% (gobj-c), +0.07% (timeranger2). Placement. |

The objects on the path of the echoes (`C_TCP`, `C_PROT_TCP4H`,
`C_CHANNEL`, `C_IOGATE`, `gobj.c`, `yev_loop`, `ytls`) have the same machine
code in both releases. Only the six objects that 7.29.2 changes differ, and
the one function of them on a measured path, `append_content()`, is 23
instructions shorter. The appends benchmark that runs its loop measured
-0.09% (t = -0.1). In the binary of the echo, 17,672 of the 17,880 functions
moved by about 700 bytes, and 412 of them to another 64-byte alignment. The
TLS echo, -2.68% (t = -2.8), stays inside its noise and moves the same way:
-2.18% and -1.24% when measured again, +0.79% relinked with the libraries of
7.29.0. Over the three rotations (28 rounds) the echoes are about 2% slower.
The code is the same, so the cause is where the code is placed, not what it
does. The yunos are 0 to 8 KB larger (stripped).

## 7.29.0 against 7.28.8

7.29.0 lets retention keep what it takes (`tranger2_archive_key_files()`), adds
the yunos that ship the archive to a backup (`archive_sender`,
`archive_keeper`), an incremental sha256 to gobj-c, and the certificate of the
peer to ytls and `C_TCP` (mutual TLS). Measured against 7.28.8, the last
release with a study: 7.28.9 to 7.28.11 shipped none and are inside the
comparison (they changed the date reading of gobj-c, `C_WEBSOCKET` and
`C_YUNO`). Every benchmark whose binary links that code ran, 47 figures, 8
rounds. The raw event loop and MQTT run none of it. The report:
[7.29.0.html](https://github.com/artgins/yunetas/blob/7.29.0/performance/reports/7.29.0.html)
([view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.29.0/performance/reports/7.29.0.html)).

```{figure} ./_static/perf/perf_change_7.29.0.svg
:alt: The change of the time one operation takes, 7.29.0 against 7.28.8, for 47 figures; the largest moves are the treedb save +4.3% of time, the TLS echo -3.1% and the TCP echo -2.7% of round trips, and the read with an iterator +3.0%, all on code that did not change.
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds.
```

```{figure} ./_static/perf/perf_throughput_7.29.0.svg
:alt: Operations per second on one core in 7.29.0: 430,866 appends, 354,461 appends with a live reader, 573,331 records read, 409,551 records read page by page, 61,798 TCP echoes, 47,606 with an append, 45,296 TLS echoes, 36,371 with an append, 12,908 BFF logins, 28,015 inter-yuno event round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price. 41 of the 47 figures stay inside their noise. Six moved outside it,
all on code that did not change in the measured path:

| Figure | 7.28.8 | 7.29.0 | Change | Why |
|--------|--------|--------|--------|-----|
| TCP echo (`perf_tcp_test4`) | 63,506 | 61,798 | -2.7% (t = -4.3) | The TCP path in the clear is the same code (`C_TCP` changed only after a TLS handshake). The 7.29.0 binary relinked with the libraries of 7.28.11: 63,373 against 62,190 (10 rounds). With only the root-linux of 7.28.11, whose code on that path is the same: 61,505. Placement. |
| TLS echo (`perf_tcps_test4`) | 46,759 | 45,296 | -3.1% (t = -3.6) | Five builds in one rotation (10 rounds): 45,875 in 7.28.8, 45,910 in 7.28.9, 45,353 in 7.28.10, 45,434 in 7.28.11, 44,785 in 7.29.0: steps of about 1%, none outside its noise. The TLS echo that also appends every message, the same TLS code, measured +1.3%. Placement. |
| treedb: update a node and save it | 4.014 us | 4.186 us | +4.3% (t = 5.5) | `tr_treedb.c` and the append of timeranger2 are the same code. Relinked with the libraries of 7.28.11: 4.112 against 4.147 us (+0.85%). With only the timeranger2 of 7.28.11: 4.205 us, slower. Placement. |
| Appends with a live reader | 342,402 | 354,461 | +3.5% (t = 3.8) | The same append code. Not claimed. |
| Records read with an iterator | 556,692 | 573,331 | +3.0% (t = 3.5) | The same read code. Not claimed. |
| 400 000 appends into 20 000 files (`build_appends`) | 1,301 ms | 1,274 ms | -2.1% (t = -3.4) | The same append code. Not claimed. |

The yunos are 0.2% larger (stripped): the new code, off the measured paths.

## 7.28.8 against 7.28.5

7.28.8 makes `json2gbuf()` say when it cannot dump a json whole (it now looks
at the result of the dump), stops msg2db freeing the defaults of its schema,
and indents the machine trace four spaces per level, formatting its line a
third faster. Of that, only `json2gbuf()` is on the path of a benchmark: it
dumps every message between yunos, which `perf_ievent` runs. The trace runs
only with a trace on, and msg2db has no benchmark. So this is a short study:
`perf_ievent` alone, against 7.28.5, the last release with a study (7.28.6 and
7.28.7 changed the controlcenter and the scaffolding tools, which no
benchmark runs), before the tag. 8 rounds, its figure here and in its
`.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.28.8.svg
:alt: The change of the time one inter-yuno round trip takes, 7.28.8 against 7.28.5: within its noise, -1.24% round trips per second (t = -1.9).
:width: 100%

The change of the time one operation takes, left of zero is faster. Grey is
within the noise of its rounds.
```

No price. The inter-yuno round trips measured 27,537 per second against
27,881, -1.24% (t = -1.9), inside the noise of their rounds.

## 7.28.5 against 7.28.4

7.28.5 writes again the code of others that the MIT license of the SDK cannot
carry: the date reader of `helpers.c`, the string switch of `helpers.h`
(`SWITCHS`), `run_process2()`, `copyfile()`, `replace_string()` and the SHA-1
and base64 of the websocket handshake. Two of them are on the path of a
benchmark: `SWITCHS`, which `tr_treedb` runs, and the handshake, which an
inter-yuno connection runs once. So this is a short study: only the
benchmarks of the treedb (`perf_tr_treedb`, `perf_tr_treedb_read`,
`perf_c_treedb`) and of the inter-yuno events (`perf_ievent`), 18 figures,
against 7.28.4, the last release with a study, before the tag. 8 rounds, its
figures here and in its `.json`, with no report page of its own. The other
figures run no changed code. Their last measure is the study of 7.28.4.

```{figure} ./_static/perf/perf_change_7.28.5.svg
:alt: The change of the time one operation takes, 7.28.5 against 7.28.4, one bar per figure, for the 18 figures of the treedb and of the inter-yuno events. No price and no gain: every one within its noise; the largest change is the link or unlink of two nodes, +1.67% (t = 2.4).
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

No price. Every one of the 18 figures stays inside its noise: the largest
change is the link or unlink of two nodes, +1.67% (t = 2.4), and the
inter-yuno round trips measured +0.28% (t = 0.3).

## 7.28.4 against 7.28.2

7.28.4 changes three things in C. A queue gate (`C_QIOGATE`) refuses a message
its queue cannot save and goes on, instead of aborting its yuno: it checks the
free space of its disk once a second. Every yuno reads its memory and the free
space of its disks once a second, for its stats. And the controlcenter sends
the steps of a stop, a pause or a report at once. None of them is on the path
of a benchmark. It is measured against 7.28.2, the last release with a study,
before the tag. 7.28.3 (the stop of the agent) is inside it. A fix release: 8
rounds, 12 for the appends and the reads, its figures here and in its
`.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.28.4.svg
:alt: The change of the time one operation takes, 7.28.4 against 7.28.2, one bar per figure. No price and no gain: every one of the 50 figures within its noise. The TLS echo measured +1.87% round trips (t = 3.5) in the rotation and +0.99% (t = 1.0) in a controlled re-run of 10 rounds.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

No price. Every one of the 50 figures stays inside its noise. One crossed it
in the rotation of the study: the TLS echo, +1.87% round trips (t = 3.5, 8
rounds). Run again alone, 7.28.2 and 7.28.4 alternated for 10 rounds, it
measured +0.99% (t = 1.0). The changed code is not on its path. The yunos are
4 KB bigger stripped, the controlcenter 12 KB.

This run measured 7.28.2 again, and lower than its own report: 419,617 appends
per second against 434,385, the TCP echo 57,933 round trips per second against
62,915, the open of 40 treedbs 0.322 s against 0.253 s. The code is the same,
so it is the machine on that day. That is why the trend above has a dip at
7.28.4: read the change of a release against the A/B of its own report, where
both sides ran on the same day.

## 7.28.2 against 7.28.0

7.28.2 makes every yuno read its signals again when that read ends while the
yuno runs: up to 7.28.1 it went deaf to SIGQUIT and the rest, and only a
SIGKILL ended it (`read_signals_again()` in `c_yuno.c`). The change runs once
per signal. It is measured against 7.28.0, the last release with a study,
before the tag. 7.28.1 (the agents' pid file) is inside it. A fix release: a
smaller study (8 rounds, 12 for the appends and the reads), its figures here
and in its `.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.28.2.svg
:alt: The change of the time one operation takes, 7.28.2 against 7.28.0, one bar per figure. No price and no gain: every one of the 50 figures within its noise. The TCP echo with an append measured -0.94% (t = -5.3) in the rotation and +0.64% (t = 0.6) in a controlled re-run of 10 rounds.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

No price. Every one of the 50 figures stays inside its noise. One crossed it
in the rotation of the study: the TCP echo with an append per message,
-0.94% (t = -5.3, 8 rounds). Run again alone, 7.28.0 and 7.28.2 alternated
for 10 rounds, it measured +0.64% (t = 0.6). The changed code is not on its
path. The yunos are the same size (stripped: +0 or +4 KB).

## 7.28.0 against 7.27.11

7.28.0 is a performance round over the whole C SDK, taken from an audit
and reviewed commit by commit, and it makes jansson Yuneta's own JSON library
(`github.com/artgins/jansson`, tag `2.15.1-yuneta.1`). It is measured against
7.27.11, the last release with a study, before the tag. The releases between
them (7.27.12 to 7.27.21, lite releases of the agent and the controlcenter)
changed only `c_authz.c` in the kernel and are inside the same comparison. No
figure got slower, so no tag between them had to be measured on its own.
Each release is built with its own jansson: 7.27.11 with upstream v2.15.1 and
the old patch (atomic reference counts), 7.28.0 with the fork, built with
`JANSSON_THREAD_SAFE_REFCOUNT=OFF`. The report, with its charts:
[7.28.0.html](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.28.0/performance/reports/7.28.0.html).

```{figure} ./_static/perf/perf_change_7.28.0.svg
:alt: The change of the time one operation takes, 7.28.0 against 7.27.11, one bar per figure. No price. 40 of 50 figures faster outside their noise: appends per second 1.9 times (225,745 to 422,850), records read per second 2.5 times (216,577 to 549,780), the reopen of a treedb 17 times (277.7 to 16.6 us per node), a treedb update saved -45%, link or unlink -37%, the TCP echo -37% and the TLS echo -35% of time, inter-yuno event round trips 2.1 times (13,226 to 27,726 per second), MQTT QoS 0 -45%, the BFF logins -34%. Within their noise: the opens of a store, the tm query, the creation of topics, the change of a topic_version, the event loop alone, one treedb list with a filter, and the rotatory (the same code, moved).
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Blue is faster outside the noise of its rounds, grey within it.
```

```{figure} ./_static/perf/perf_throughput_7.28.0.svg
:alt: Operations per second on one core in 7.28.0: 422,850 appends, 344,421 appends with a live reader, 549,780 records read, 406,169 records read page by page, 151,437 event loop echoes, 102,548 echoes with an append, 63,478 TCP echoes, 48,648 with an append, 46,810 TLS echoes, 36,937 with an append, 13,170 BFF logins, 27,726 inter-yuno event round trips, 35,770 MQTT QoS 0 round trips.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

No price. 40 of the 50 figures are faster outside their noise. The other ten
stay inside it. The event loop alone (`perf_yev_ping_pong`: io_uring, no gobj,
no json) is where it was, +0.5% (t = 1.2): the gain is in the layers above it.

**Where the gain is from.** A third build ran in the same rotation: the C
code of 7.28.0 with the jansson of 7.27.11 (8 rounds, 12 for the appends and
the reads). What it leaves of a gain is jansson's:

| Figure | 7.27.11 | 7.28.0 code, old jansson | 7.28.0 | jansson's share |
|--------|---------|--------------------------|--------|-----------------|
| Appends per second | 232,182 | 247,960 | 434,110 | 86% |
| Records read per second (iterator) | 221,213 | 241,600 | 560,963 | 86% |
| A page of 100 rows, master (us) | 260.3 | 243.5 | 189.7 | 76% |
| The json text of a treedb view (us) | 2.30 | 2.18 | 0.918 | 91% |
| Reopen a treedb (us per node) | 277.3 | 19.28 | 16.68 | 1% |
| Update a treedb node and save it (us) | 7.33 | 4.84 | 4.06 | 24% |
| TCP echo through the gobj stack (round trips/s) | 40,056 | 61,144 | 63,426 | 6% | - |
| TLS echo (round trips/s) | 30,663 | 45,123 | 47,553 | 10% |
| Inter-yuno event round trips (/s) | 13,639 | 19,527 | 28,829 | 43% |
| MQTT QoS 0 round trips (/s) | 20,009 | 33,212 | 36,826 | 13% |
| OAuth2 BFF logins (/s) | 8,773 | 10,098 | 13,319 | 62% |

timeranger2 owes most of its gain to jansson: a record is a json, dumped when
it is written and parsed when it is read (the dump gathered in a buffer, a
short string in one block, the lexer reading runs of plain bytes). The treedb
and the network owe most of theirs to the rest of the round: the open of a
treedb reads the newest record of each key only and rebuilds its hooks
indexed. A publication reads its subscriptions from a C record, and an
`EV_STATE_CHANGED` that nobody sees is not built. A websocket server
frame goes in one write. The share is of the time one operation takes.

**The rotatory.** Two of its figures measured slower in the rotation of the
study: the log record +1.0% (t = 3.4) and the audit record with its retention
+1.8% (t = 8.0). `rotatory.c` and the path of a record are the same in both
releases (`rotatory.o` has the same machine code, and `rotatory_write()` moved
7,296 bytes). A controlled rotation of five binaries, 16 rounds, ran 7.27.11,
7.28.0, and the same 7.28.0 relinked with 64, 128 and 192 bytes of pad before
the libraries: against 7.27.11 the log record measured +1.45% for 7.28.0 and
+0.47%, +0.55% and +0.32% for the moved copies, the audit record with
retention +2.16% and +0.74%, +1.06% and +0.06%. The same code moves with its
placement: code placement, not code.

**The new benchmarks.** `perf_ievent`, `perf_mqtt` and `perf_tr_treedb_read`
are new in 7.28.0. They were built in the tree of 7.27.11 too, with its
allocators, so they have both sides. `perf_tr_treedb_read` stopped at its
own N (8 000) on a build with `CONFIG_DEBUG_TRACK_MEMORY` (*"REACHED
MAX_SYSTEM_MEMORY"*: the default 64 MB of gbmem). It raises the limit now.

The yunos are 0.3% larger stripped (+29 KB to +51 KB).

## 7.27.11 against 7.27.10

7.27.11 puts the yuno in the ids of a treedb's lists. A replica names a
directory of the store after each id, and the id was unique inside one
process only, so every yuno of a realm that read the realm's authz store as a
replica shared one directory. The id is built when a treedb or a topic is
opened, never per record. It is measured against 7.27.10, the last release
with a study, before the tag. A fix release: its figures are here and in its
`.json`, with no report page of its own.

```{figure} ./_static/perf/perf_change_7.27.11.svg
:alt: The change of the time one operation takes, 7.27.11 against 7.27.10, one bar per figure. No price and no gain outside the noise: every one of the 41 figures within its noise, the appends of test_topic_pkey_integer among them (+0.03%, t = 0.1, 48 rounds). The BFF logins are the figures of a controlled three-way re-run, +0.08% (t = 0.05, 24 rounds).
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds.
```

No price. Every one of the 41 figures stays inside its noise. One figure
crossed it in the rotation of the study and was measured again: the BFF
logins, -1.69% (t = -3.3, 32 rounds). `perf_auth_bff` never calls the changed
functions (no breakpoint of them is hit under `gdb`), but the change moved its
hot code (the event loop, gobj, llhttp, jansson) 128 bytes. A controlled
re-run of 24 rounds rotated three binaries: 7.27.10, 7.27.11, and the code of
7.27.10 relinked with the placement of 7.27.11 (a pad of 120 bytes in
`tr_treedb.o`, and 17,258 of 17,926 functions at the addresses of 7.27.11). It
measured 7.27.11 +0.08% (t = 0.05). Without one slow round of 7.27.10 (5,888
against ~8,300) it is -1.15% (t = -1.6), and the code of 7.27.10 with the new
placement -1.38% (t = -1.8), the same: what moves follows the placement of
the code, not the code. Those are the figures of this report.

The treedb operations are 2-7% faster and the C_TREEDB opens 2-3.5% slower,
all within their noise (|t| < 1.5): their spread is wide at 8 and 24 rounds.
The yunos are the same size (stripped: +4 KB for `auth_bff`, -4 KB for the
agent, 0 for the others).

## 7.27.10 against 7.27.7

7.27.10 gives timeranger2 an append for a record that is already json text,
`tranger2_append_record_text()`, and gobj-c a reader of the members of a json
object from its text, `json_scan_object_members()`, with the verdict of
jansson and no node built. It is measured against 7.27.7, the last release
with a study, before the tag. 7.27.8 and 7.27.9 changed `.c` files only in
the modbus and mbus modules, which no measured binary links, so they were not
built: their measured code is the code of 7.27.7.

What the new append is for: a writer of raw history that receives frames as
text (an application's `db_events`) parsed each frame whole to read three of its
members, and dumped it again to store it. With the text path, on the same
machine and with the same SDK, it stores **2.2 times more frames per second**
(24,736 -> 53,308, 100 000 frames, 4 alternated rounds). On a Xeon E-2386G
it holds 20 000 records per second for 10.5 minutes at
55% of one core, ~27.6 us a frame (it was ~42 us). Reading three members of a
frame of ~1 KB costs 0.75 us there, against 19.85 us for the parse, delete,
dump and free of the whole.

```{figure} ./_static/perf/perf_change_7.27.10.svg
:alt: The change of the time one operation takes, 7.27.10 against 7.27.7, one bar per figure. No price. Faster outside the noise: 600 000 appends into one key -2.8% of time (t = -5.8) and 400 000 appends into 20 000 files -1.6% (t = -3.5). Every other figure within its noise, the appends of test_topic_pkey_integer among them (-0.2%, t = -0.4, 48 rounds), after the fix described below.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Green is faster outside the noise, grey is within the noise of its
rounds.
```

No price. The one loss the study found is fixed in the release: before the
tag, the json append of `test_topic_pkey_integer` measured -0.87% appends per
second (t = -2.6) and -1.18% with a live reader (t = -2.8) after 48 rounds. An
A/B with only `timeranger2.c` changed placed it in commit `8d7e2a85f`, the
split of the append in two (-1.6%, t = -3.2, and -2.0% with a reader, t = -4.0):
`append_content()` read the `system_flag` of the topic json a second time on
every append. Passing it the flag the append already read removed it
(+0.07%, t = 0.1). Every benchmark that appends was measured again with the
fix, and those are the figures of this report.

Faster outside the noise, without a change aimed at it: the appends of
`perf_timeranger2`, 600 000 into one key (-2.8% of time, t = -5.8) and
400 000 into 20 000 files (-1.6%, t = -3.5), since the same commit. The cause
was not isolated. Four figures sit at the edge of their noise after 24
rounds without crossing it, and their code did not change: the open of a
store as a replica and as the master (+1.1%), link or unlink (+1.4%), a tm
query (+1.5%). The yunos are 0.08-0.16% larger (stripped, 8-16 KB: the
scanner and the text append).

## 7.27.7 against 7.27.5

7.27.7 closes three reviews of the retention of 7.27.5: the
bounds of an iterator on a replica whose numbering a purge moved, the order
of a purge and the links of its feeds, a base read again after a failure
that passes, the reads an rt_disk follower owes after `EMFILE`, the parts of
a multi-key `C_TRANGER` iterator, `tr2list`. It is measured against 7.27.5,
the last release with a study, before the tag. 7.27.6 changed `.c` files
and shipped no study, so it ran in the same rotation: a figure that moved is
placed in the release where it moved.

```{figure} ./_static/perf/perf_change_7.27.7.svg
:alt: The change of the time one operation takes, 7.27.7 against 7.27.5, one bar per figure. One price: a forced treedb delete, +21.1% of CPU time (43.6 to 52.8 us), which appeared in 7.27.6. Every other figure within its noise: the read path of the master and of a replica (a page of 1 row on a replica +0.6%, an iterator open +1.1%), the appends +0.5%, the opens of a store, the treedb writes, the agent audit, the event loop, TCP, TLS and the BFF logins.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Red is a price, grey is within the noise of its rounds.
```

| Price | 7.27.5 | 7.27.7 | Change | Appeared in | What it buys |
|-------|--------|--------|--------|-------------|--------------|
| treedb: forced delete of a node (CPU per operation) | 43.6 us | 52.8 us | +21.1% (t = 41) | 7.27.6, commit `503c23efb` (7.27.6: 52.7 us, 7.27.7 +0.3% on it, t = 0.8) | Every key a delete removes is first moved out of `keys/` whole, by a `rename()`, then removed. A removal that failed half way left part of the key's files: the key, read again from them, moved the rows after the hole, and its next appends took `g_rowid`s that followers and clients had seen. 7.27.5 moved only a key with a base. |

The 9.2 us split in two, measured with an attribution build of 7.27.7 that
reads the start time of the process once (never shipped): 47.7 us, so about
5 us is `process_start_time()` -- a read of `/proc/self/stat`, made at every
delete to name the moved directory -- and about 4 us the `rename()`. The
start time of a process does not change, so that half can be paid once per
process.

Every other figure moved inside its spread (|t| < 3): the read path of the
master and of a replica (48 rounds, and a page of 1 row on a replica 6.27 ->
6.31 us), the appends (+0.5%), the opens of a store, the treedb writes, the
agent audit, the event loop, TCP (+2.4% round trips, t = 2.3, 24 rounds),
TLS and the BFF logins. The yunos are 0-0.08% larger (stripped, at most
8 KB).

## 7.27.5 against 7.27.0

7.27.5 gives timeranger2 retention: a store deletes the old files of a key and
keeps the `g_rowid` of every row that stays. This study compares it with
7.27.0, the last release with a study, so it covers 7.27.1 to 7.27.5. It
replaces the one written the day after the release against 7.27.4, a release
nobody had measured. Each move is placed in the release where it appeared: the
read path ran once more on every tag from 7.27.0 to 7.27.5 and on two commits
of 7.27.5. It adds the read path of an iterator to the benchmarks
(`perf_timeranger2 read`), because the price of this release is there.

```{figure} ./_static/perf/perf_change_7.27.5.svg
:alt: The change of the time one operation takes, 7.27.5 against 7.27.0, one bar per figure. Prices, all of them from 7.27.5: on a replica, a page of 1 row +18.0% (5.25 to 6.20 us), a filtered page of 1 row +21.5% (4.08 to 4.95 us), an iterator open +6.9% (16.5 to 17.7 us), a filtered open +8.5%, a page of 100 rows +1.5%; a forced treedb delete +3.9%. Every other figure within its noise, the master's read path among them.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Red is a price, grey is within the noise of its rounds.
```

| Price | 7.27.0 | 7.27.5 | Change | Appeared in | What it buys |
|-------|--------|--------|--------|-------------|--------------|
| A page of 1 row, as a replica | 5.25 us | 6.20 us | +18.0% (t = 17) | 7.27.5, commit `83a771089` | Before every iterator open and every page, a replica `stat()`s the first md2 file of the key (`check_purge_before_read()`), purged or not: it notices a purge of the master whose signal it did not hear (an overflow of its watch, a follower down while the master purged, a replica without a follower) before the read meets files that are gone. About 1 us per call. |
| A filtered page of 1 row, as a replica | 4.08 us | 4.95 us | +21.5% (t = 40) | 7.27.5, `83a771089` | The same check. |
| Open an iterator, as a replica | 16.5 us | 17.7 us | +6.9% (t = 9.4) | 7.27.5, `83a771089` | The same check, made once by the open (a multi-key iterator pays it per key). |
| Open a filtered iterator, as a replica | 11.8 us | 12.8 us | +8.5% (t = 13) | 7.27.5, `83a771089` | The same check. |
| A page of 100 rows, as a replica | 264.1 us | 268.1 us | +1.5% (t = 3.5) | 7.27.5, commit `bd3fdce51` | A page of an unfiltered iterator counts its rows as positions among the live rows (`g_rowid` = purged + position), so the base of the key is read for every row. The master's page moves the same way (+1.1% here, t = 1.7). |
| treedb: forced delete of a node (CPU) | 42.9 us | 44.5 us | +3.9% (t = 2.5) | 7.27.5 (7.27.4: 42.0 us) | A key delete first looks for the key's base (`.purged`, one `access()`): a key with a base is moved out of `keys/` whole before it is removed, so a crash never separates its files from its base. |

How they were placed, the read phase alone, 24 rounds, every build in one
rotation (us per operation):

| Case | 7.27.0 | 7.27.1 | 7.27.2 | 7.27.3 | 7.27.4 | `bd3fdce51` | `83a771089` | 7.27.5 |
|------|--------|--------|--------|--------|--------|-------------|-------------|--------|
| A page of 1 row, replica | 5.13 | 5.12 | 5.16 | 5.22 | 5.12 | 5.19 | 6.03 | 6.10 |
| A filtered page of 1 row, replica | 3.98 | 3.98 | 3.98 | 4.00 | 3.98 | 4.02 | 4.79 | 4.89 |
| Iterator open, replica | 16.1 | 16.1 | 16.1 | 16.2 | 16.2 | 16.4 | 17.2 | 17.5 |
| Filtered iterator open, replica | 11.5 | 11.4 | 11.5 | 11.7 | 11.5 | 11.7 | 12.6 | 12.7 |
| A page of 100 rows, replica | 261.0 | 260.3 | 264.6 | 260.6 | 261.7 | 266.4 | 267.0 | 265.9 |
| A page of 100 rows, master | 257.9 | 258.8 | 262.8 | 259.6 | 261.7 | 265.7 | 265.7 | 264.6 |

7.27.1 to 7.27.4 read at 7.27.0's speed. The check of a replica comes with
`83a771089` (*the followers hear a purge of old key files*). A page of 100
rows moves with `bd3fdce51` (*`tranger2_delete_key_files()`, the master side
of retention*), on the master too. The check stays: skipping it while the
replica seems to have missed nothing leaves a window (a signal not yet read
from the event queue) in which a read opens a deleted file.

The master's read path, the appends (+1.1%), the opens of a store, the treedb
writes, the agent audit, the event loop, TCP, TLS and the BFF logins moved
inside their noise: the gobj and TCP changes of 7.27.2 to 7.27.4 cost
nothing measurable. 7.27.1 changed only the external libraries (OpenSSL
3.6.3 -> 3.6.5, PCRE2). Both sides here run with those of 1.24, and that
change was measured on its own when it shipped (the TLS echo -0.9%, t =
-0.6). The yunos are 0.4-0.5% larger than in the 7.27.0 report (stripped,
about 50 KB): retention.

## 7.27.0 against 7.26.9

7.27.0 is a hardening release (nineteen more rounds of review): the command
parser types every parameter, secrets are masked in more places of the logs,
the walks of the gobj tree survive a callback that destroys a child, and a NUL
in an id, a pkey2 value, an fkey reference or a string of a record is refused.
It holds its speed: 30 of the 31 A/B figures stay inside the noise of their
rounds, and the one outside it is a price with its cause.

```{figure} ./_static/perf/perf_change_7.27.0.svg
:alt: The change of the time one operation takes, 7.27.0 against 7.26.9, one bar per figure. Price: a treedb update in memory, +6.5% of CPU time (2.31 to 2.46 us), the NUL checks of each write. Every other figure within its noise: the appends +1.0% (t = 2.3), the reads, the opens of a store, the event loop, TCP and TLS through the gobj stack, the BFF logins and the agent audit.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Red is a price, grey is within the noise of its rounds.
```

| Price | 7.26.9 | 7.27.0 | Change | What it buys |
|-------|--------|--------|--------|--------------|
| treedb: update a node in memory (CPU per operation) | 2.31 us | 2.46 us | +6.5% (t = 5.4) | The NUL checks of every treedb write: the id and each pkey2 value, and a walk of the kw for a NUL before any fkey reference is read. A NUL cut a name where C read it, so a node was indexed under one name and saved with another. Attributed by relinking (`perf` is not permitted on the machine): the 7.26.9 timeranger2 library with the 7.27.0 gobj-c is not slower, and the 7.27.0 `tr_treedb.c` with only those two checks taken out runs at 2.328 us against 2.327 us of 7.26.9. | 1.16 |

The saved update moved +3.9% (t = 1.7), inside its noise. The attribution run,
16 quieter rounds, measured +3.6% (t = 4.4) with the checks and -0.4% without
them: the same price, about 0.1 us of CPU per write. Everything else moved
inside its spread (|t| < 3), the price of 7.26.9 included (the event loop echo
that appends every message, +0.7% against 7.26.9). The yunos are 1.3-1.4%
larger (stripped, about 140 KB): the masking of secrets, the typed command
parser and the new checks.

## 7.26.9 against 7.26.0

7.26.9 is a hardening release (sixteen rounds of review): the kw readers, the
names taken from data, two name rules, the logger and what C_NODE accepts
from a peer. This study compares it with 7.26.0, the last release with a
study, so it covers 7.26.1 to 7.26.9. It replaces the one made at the tag
against 7.26.8, a release nobody measured. Each move is placed in its
release, and in its commit where that was cheap, by building the tags and
commits between them. One of its changes is a gain: the treedb looks its
topics, hooks and fkeys up by key (`KWID_GET_BY_KEYS()`) instead of formatting
a path and splitting it again on every call.

```{figure} ./_static/perf/perf_change_7.26.9.svg
:alt: The change of the time one operation takes, 7.26.9 against 7.26.0, one bar per figure. Faster: a treedb link or unlink -12.2%, deleting a parent -10.1%, reopening a treedb -9.2%, a forced delete -3.7%. Prices: the first open of 40 treedbs +6.7% (7.26.7, the __icons__ topic), 600 000 appends to one key +4.1% and 400 000 appends into 20 000 files +2.3% (7.26.9). Every other figure within its noise, the read path, the event loop and the network among them.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Blue is faster, red is a price, grey is within the noise of its
rounds.
```

| Faster | 7.26.0 | 7.26.9 | Change | Appeared in | Why |
|--------|--------|--------|--------|-------------|-----|
| treedb: link or unlink two nodes (CPU per operation) | 8.59 us | 7.54 us | -12.2% (t = -18) | 7.26.9, mostly `f4be7d750` (7.26.8 8.62, `9d8f7c584` 8.28, `f4be7d750` 7.53 us) | The hook map and the fkey column looked up by key, one hash lookup per segment. | 4.70 |
| treedb: delete a parent with its children | 2,536 us | 2,281 us | -10.1% (t = -6.5) | 7.26.9, mostly `f4be7d750` | The same lookups, once per child. |
| treedb: open (per node loaded) | 311.6 us | 282.8 us | -9.2% (t = -11) | 7.26.9, mostly by `9d8f7c584` (309.5 -> 286.7 us) | The same lookups, for every node linked again. Most of it comes with the commits that read a name from data as a key. |
| treedb: forced delete | 44.3 us | 42.6 us | -3.7% (t = -3.1) | 7.26.9 | The same lookups of the hooks it walks. |

| Price | 7.26.0 | 7.26.9 | Change | Appeared in | What it buys |
|-------|--------|--------|--------|-------------|--------------|
| C_TREEDB: first open of 40 treedbs (`perf_c_treedb` seed) | 10.29 s | 10.97 s | +6.7% (t = 5.7) | 7.26.7, commit `50c6cd78f` (7.26.6 10.33 s, 7.26.7 10.98 s) | Every treedb has a system topic `__icons__` for the icons a user adds, created at its first open: 40 topics more, each with its fsyncs. A one-time cost. The everyday open did not move (+1.2%, t = 0.4). |
| 600 000 appends to one key (`perf_timeranger2` `tm_build_appends`) | 1,604 ms | 1,669 ms | +4.1% (t = 7.3) | 7.26.9, in steps over its commits | About 0.11 us per append: the kw calls of each append, hardened -- the readers that answer what the kw holds (`df6c5f06a`, `ac9165b82`: +1.0%), a name from data read as a key (`6193b002c`: +1.7%), `9d8f7c584` +0.6%, the rest after. |
| 400 000 appends into 20 000 files (`build_appends`) | 1,550 ms | 1,586 ms | +2.3% (t = 4.4) | 7.26.9, the same steps | The same. |

The main append benchmark (`test_topic_pkey_integer`, 4 link layouts) moved
+0.7% (t = 0.6). The price the study at the tag reported and failed to trace,
the event loop echo that appends every message (-3.9% against 7.26.8), is not
there against 7.26.0 (-0.2%, t = -0.2): 7.26.8 had measured high that day.
Every other figure moved inside its spread (|t| < 3), the read path of the
master and of a replica among them. The binaries are 0.16-0.24% larger
(stripped) than in the report of 7.26.0.

## 7.26.0 against 7.25.22

7.26.0 changes how timeranger2 reads and how its followers hear deletes: the
md2 rows of a scan are read 1024 at a time with one `pread()`, and the match
condition is parsed once per scan. The tm markers of 7.25.5..7.25.22 are gone,
so a tm condition filters every row of any topic. A key delete reaches the
rt_disk followers with the master's delete sequence. And a link in a treedb
publishes the relationship (`with_link_events` on by default), not the parent
collapsed whole.

```{figure} ./_static/perf/perf_change_7.26.0.svg
:alt: The change of the time one operation takes, 7.26.0 against 7.25.22, one bar per figure. Faster and claimed: a tm query of a topic 7.25.22 had not marked, -96.8% of time (402 to 12.8 ms); reading a history, -14% of time (+16.7% records per second) and page by page (+16.1%); opening a treedb, -20.3%; opening a store as a replica, -12.6%. Prices: a tm query of a topic 7.25.22 had marked, +69.9% (7.55 to 12.8 ms); creating 10 topics, +96.7%; the first open of 40 treedbs, +55.4%. Every other figure within its noise.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Blue is faster, red is a price paid on purpose, grey is within the
noise of its rounds.
```

| Faster | 7.25.22 | 7.26.0 | Change | Why |
|--------|---------|--------|--------|-----|
| A tm query of one minute, a topic 7.25.22 had not marked (1 key, 30 files x 20 000 rows) | 401.6 ms | 12.8 ms | -96.8%, 31x (t = -45) | The md2 rows read 1024 at a time with one `pread()` (an `lseek()` and a `read()` each before), and the match condition parsed into a C struct once per scan (~15 json lookups per row before). | - |
| Records read per second, every record of 2 keys (`test_topic_pkey_integer_iterator2`) | 184,338 | 215,157 | +16.7% (t = 17) | The same two changes. |
| Records read per second, page by page (`test_topic_pkey_integer_iterator5`) | 166,017 | 192,697 | +16.1% (t = 19) | The same two changes, on the read of a GUI. |
| treedb: open (per node loaded, `perf_tr_treedb` `reopen`) | 390.3 us | 311.2 us | -20.3% (t = -15) | A treedb loads its topics through the same scans. |
| Open a store as a replica, 20 000 md2 files | 108.4 ms | 94.8 ms | -12.6% (t = -8.7) | The load no longer looks for a tm marker beside each md2 file: the markers are gone. The master's open did not move. |

| Price | 7.25.22 | 7.26.0 | Change | What it buys |
|-------|---------|--------|--------|--------------|
| A tm query of one minute, a topic 7.25.22 had marked | 7.55 ms | 12.8 ms | +69.9% (t = 16) | The tm markers are gone (an API removal): a tm condition filters every row and no file is skipped by its tm range, correct on any topic and after any rollback. The block reads keep it at 1.7x the marked topic, not the 53x of an unmarked one. | - |

Fixed before the tag: a master that opens a topic makes its `delete_seq.json`
(the record of the delete sequence, which a follower takes as the sign that
its master signals each delete in order). Written durably -- a file fsync, a
rename and a directory fsync per topic -- it doubled the creation of 10
topics (131.4 -> 258.5 ms) and made the first open of 40 treedbs (400 topics)
55% longer (10.42 -> 16.19 s). It holds 0 and is made again if lost, so it is
written NOT durably now: 134.0 ms and 10.33 s, within the noise of 7.25.22
(the 7.26.0 side measured again after the fix, 8 rounds).

Not measured: a key delete on a topic with an rt_disk feed. No benchmark
deletes keys under a feed. By construction, such a delete writes the record of
its sequence first, two fsyncs and a rename more than 7.25.22 did. A topic
without feeds pays nothing.

Every other figure moved inside its spread (|t| < 3), on paths that changed
or not. The binaries are 0.04-0.15% larger (stripped).

The method: 7.25.22 and 7.26.0 each built from their own tree (a git worktree
of the 7.25.22 tag with the same `.config` and compiler, where only the kernel
libraries, the modules, `performance/c/` and the three ctest binaries were
built), the two binaries of each benchmark run alternately, the order flipped
every round, with a `sync` and a 3 s pause before each run: 8 rounds, 24 for
the three timeranger2 ctest binaries. `outputs_ext` was shared: linux-ext-libs
did not change. The treedb figures are CPU time of the process.

## What one machine does with 7.26.0

The 7.26.0 side of the same run: 8 rounds (24 for the ctest binaries), mean
of the rounds, on the machine described below.

```{figure} ./_static/perf/perf_throughput_7.26.0.svg
:alt: Operations per second on one core with Yuneta 7.26.0. timeranger2 appends 224 K, appends with a live reader 190 K, timeranger2 reads 215 K, reads page by page 193 K, the io_uring event loop alone 149 K, the event loop with a timeranger2 append per message 86.1 K, the full gobj stack over TCP 39.5 K, TCP with an append 30.4 K, TLS 29.8 K, TLS with an append 23.9 K, OAuth2 BFF logins 8.6 K.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

| Figure | Benchmark | 7.26.0 |
|--------|-----------|--------|
| Records stored per second, one key-indexed topic | `test_topic_pkey_integer` | 223,864 +- 12,198 |
| The same, with a live reader (an rt list) | `test_topic_pkey_integer` | 189,539 +- 7,784 |
| Records stored per second, one key, 600 000 appends | `perf_timeranger2` `tm_build_appends` | 354,343 +- 10,491 |
| Records read per second, every record of 2 keys, one callback each | `test_topic_pkey_integer_iterator2` | 215,157 +- 7,268 |
| Records read per second, page by page | `test_topic_pkey_integer_iterator5` | 192,697 +- 4,480 |
| Open a store as master, 20 000 md2 files | `perf_timeranger2` | 81.9 ms | - |
| A tm query of one minute of a key (every row read) | `perf_timeranger2` | 12.8 ms | - |
| treedb: update a node in memory / saved | `perf_tr_treedb` | 2.49 us / 7.80 us | 1.16 |
| treedb: link or unlink / create / forced delete | `perf_tr_treedb` | 8.65 us / 65.6 us / 43.7 us |
| C_TREEDB: open 40 treedbs, schema unchanged | `perf_c_treedb` | 0.335 s | 0.266 |
| One log line of 300 bytes | `perf_rotatory` | 374 ns |
| One agent audit record / flushed | `perf_rotatory` | 570 ns / 1,257 ns | - |
| Event loop echo, 1 KB messages / with an append | `perf_yev_ping_pong`, `perf_yev_ping_pong2` | 149.0 K / 86.1 K msg/s | - |
| gobj stack, TCP round trips / with an append | `perf_tcp_test4`, `perf_tcp_test5` | 39,511 / 30,378 per s |
| gobj stack, TLS (OpenSSL 3.6.3) round trips / with an append | `perf_tcps_test4`, `perf_tcps_test5` | 29,762 / 23,907 per s |
| OAuth2 BFF logins (HTTP, 5 clients, mock IdP) | `perf_auth_bff` | 8,622 per s |
| Binary size of a yuno, fully static with OpenSSL | `outputs/yunos/*` | 10.2-10.6 MB stripped, +0.04% to +0.15% against 7.25.22 |

## 7.25.22 against 7.25.21

7.25.22 closes two reviews -- of 7.25.21, and of the fixes made for it -- and
the open defects of the list it inherited: the agents run as native systemd
units. A connection can be dropped from any callback of TLS or TCP without a
use of freed memory. A yuno alive but not connected can be killed. The rt_disk
followers of timeranger2 hear what they used to lose. C_AUTHZ and the IdP stop
handing roles and keys to whoever asks. A stats reset resets.

```{figure} ./_static/perf/perf_change_7.25.22.svg
:alt: The change of the time one operation takes, 7.25.22 against 7.25.21, one bar per figure. Faster and claimed: a forced treedb delete, -39% of time, because a delete no longer walks every open key. Moved outside their spread on code that did not change, not claimed: the appends of a store of many keys (-8.5% of time), 600 000 appends (+1.9%, +1.6% with a live reader) and a treedb update in memory (+5.0%). Every other figure within its noise.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Blue is faster, grey is within the noise of its rounds, or
placement.
```

| Faster | 7.25.21 | 7.25.22 | Change | Why |
|--------|---------|---------|--------|-----|
| treedb: forced delete (2000 deletes, 100 000 nodes) | 69.8 us | 42.5 us | -39.1% (t = -62) | A delete no longer walks every key with an open file to close the descriptors of the one deleted. |

Four figures moved outside their spread on code that did not change in this
release, and none is claimed:

| Moved | 7.25.21 | 7.25.22 | Change | Why it is not claimed |
|-------|---------|---------|--------|-----------------------|
| Appends per second (`test_topic_pkey_integer`) | 228,532 | 224,185 | -1.9% (t = -4.6) | `tranger2_append_record()` and everything it calls are the same in both releases. | - |
| The same, with a live reader | 194,479 | 191,447 | -1.6% (t = -3.3) | The same append, and the rt_mem feed did not change. |
| Appends to a store of many keys (`build_appends`) | 1,709 ms | 1,564 ms | -8.5% (t = -9.9) | The same append code, faster here and slower above. |
| treedb: update a node in memory | 2.30 us | 2.41 us | +5.0% (t = 8.2) | `tr_treedb.c`, `kwid.c` and jansson did not change. The gobj-c functions it can reach changed only in their trace branches. The same figure moved -5.2% the other way in the A/B of 7.25.21, on unchanged code too. | 1.16 |

Both releases are built whole, so the code lands at other addresses, which
alone moves a figure by a few percent: that is placement, not speed, and it is
said with its figure. The binaries are 0.4-0.5% larger (stripped).

The method: 7.25.21 and 7.25.22 each built from their own tree (a git worktree
of the 7.25.21 tag with the same `.config` and compiler, where only the kernel
libraries, `modules/c/test`, `performance/c/` and the three ctest binaries were
built), the two binaries of each benchmark run alternately, the order flipped
every round, with a `sync` and a 3 s pause before each run: 8 rounds, 24 for
the three timeranger2 ctest binaries. `outputs_ext` was shared: linux-ext-libs
did not change.

## What one machine does with 7.25.22

The 7.25.22 side of the same run: 8 rounds (24 for the ctest binaries), mean
of the rounds, on the machine described below.

```{figure} ./_static/perf/perf_throughput_7.25.22.svg
:alt: Operations per second on one core with Yuneta 7.25.22. timeranger2 appends 224 K, appends with a live reader 191 K, timeranger2 reads 189 K, reads page by page 169 K, the io_uring event loop alone 150 K, the event loop with a timeranger2 append per message 84.8 K, the full gobj stack over TCP 38.3 K, TCP with an append 30.6 K, TLS 29.7 K, TLS with an append 24.5 K, OAuth2 BFF logins 8.6 K.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

| Figure | Benchmark | 7.25.22 |
|--------|-----------|---------|
| Records stored per second, one key-indexed topic | `test_topic_pkey_integer` | 224,185 +- 3,339 |
| The same, with a live reader (an rt list) | `test_topic_pkey_integer` | 191,447 +- 3,677 |
| Records stored per second, one key, 600 000 appends | `perf_timeranger2` `tm_build_appends` | 362,758 +- 6,468 |
| Records read per second, every record of 2 keys, one callback each | `test_topic_pkey_integer_iterator2` | 189,390 +- 3,336 |
| Records read per second, page by page | `test_topic_pkey_integer_iterator5` | 169,121 +- 3,810 |
| Open a store as master, 20 000 md2 files | `perf_timeranger2` | 79.6 ms | - |
| A tm query of one minute of a key (migrated topic) | `perf_timeranger2` | 7.47 ms | - |
| treedb: update a node in memory / saved | `perf_tr_treedb` | 2.41 us / 7.75 us | 1.16 |
| treedb: link or unlink / create / forced delete | `perf_tr_treedb` | 8.63 us / 63.3 us / 42.5 us |
| C_TREEDB: open 40 treedbs, schema unchanged | `perf_c_treedb` | 0.333 s | 0.266 |
| One log line of 300 bytes | `perf_rotatory` | 369 ns |
| One agent audit record / flushed | `perf_rotatory` | 568 ns / 1,232 ns | - |
| Event loop echo, 1 KB messages / with an append | `perf_yev_ping_pong`, `perf_yev_ping_pong2` | 150.5 K / 84.8 K msg/s | - |
| gobj stack, TCP round trips / with an append | `perf_tcp_test4`, `perf_tcp_test5` | 38,292 / 30,571 per s |
| gobj stack, TLS (OpenSSL 3.6.3) round trips / with an append | `perf_tcps_test4`, `perf_tcps_test5` | 29,663 / 24,528 per s |
| OAuth2 BFF logins (HTTP, 5 clients, mock IdP) | `perf_auth_bff` | 8,581 per s |
| Binary size of a yuno, fully static with OpenSSL | `outputs/yunos/*` | 10.2-10.6 MB stripped, +0.4% to +0.5% against 7.25.21 |

## 7.25.21 against 7.25.20

7.25.21 is a security and correctness release: credentials are masked in
every trace, in every kw the kernel dumps, in the traffic dumps and in
`view-config`. A gbuffer can be marked secret (hidden from the dumps, wiped
when it is freed, never serialized). `C_TCP` and `C_TCP_S` stop and start
again cleanly and count their connections. The rt_disk feeds of timeranger2
hear every delete. None of it is on the paths that run every second at the
default trace levels: the masking runs only when a trace prints. On those
paths a secret gbuffer costs the test of one flag, and a TCP send one key
lookup (the `__secret__` flag of `EV_TX_DATA`).

```{figure} ./_static/perf/perf_change_7.25.21.svg
:alt: The change of the time one operation takes, 7.25.21 against 7.25.20, one bar per figure. Every bar is within the noise of its rounds or explained as code placement: the TCP echo through the gobj stack (+4.8% round trips), the BFF logins (+3.1%) and 600 000 appends to one key (-3.7% of time) moved outside their spread, faster, and are not claimed. Nothing slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Grey is within the noise of its rounds, or placement. No bar is
red: nothing is slower beyond its noise, and no bar is blue: nothing is
claimed faster.
```

Nothing got slower beyond the spread of its rounds. Three figures moved
outside it, all of them faster, and none is claimed as a gain:

| Moved | 7.25.20 | 7.25.21 | Change | Why it is not claimed |
|-------|---------|---------|--------|-----------------------|
| TCP echo through the gobj stack | 37,909 | 39,715 round trips/s | +4.8% (t = 6.2) | No change takes work off this path (a TCP send gained a key lookup), and the TLS echo, which runs the same `C_TCP` code, did not move (-0.7%). | - |
| OAuth2 BFF logins | 8,350 | 8,606 per s | +3.1% (t = 3.2) | `c_auth_bff.c` changed by one line. The HTTP path did not change. |
| 600 000 appends to one key (`tm_build_appends`) | 1,720 | 1,656 ms | -3.7% (t = -3.2) | `tranger2_append_record()` is the same in both releases. The same benchmark moved +3.6% the other way in the 7.25.20 report. |

Both releases are built whole, so the code lands at other addresses, which
alone moves a figure by a few percent (2.5% on an append, measured for
7.25.5): that is placement, not speed. The main append benchmark,
`test_topic_pkey_integer`, 24 rounds, moved +1.3% (223,031 -> 225,883
appends/s), inside its spread. The binaries are 0.6-0.9% larger (stripped),
the code of the masking.

The method: 7.25.20 and 7.25.21 each built from their own tree (a git
worktree of the 7.25.20 tag with the same `.config` and compiler, where only
the kernel libraries, `modules/c/test`, `performance/c/` and the three ctest
binaries were built), the two binaries of each benchmark run alternately, the
order flipped every round, with a `sync` and a 3 s pause before each run: 8
rounds, 24 for the three timeranger2 ctest binaries. `outputs_ext` was shared:
linux-ext-libs moved from 1.22 to 1.23 in this release, but only in how
openresty is downloaded, and no library changed version.

## What one machine does with 7.25.21

The benchmarks of `performance/c/` on the build of 7.25.21 at tag time, 5
rounds. The appends and reads of the ctest binaries are the 7.25.21 side of
the A/B run (24 rounds). Mean of the rounds, on the machine described below.

```{figure} ./_static/perf/perf_throughput_7.25.21.svg
:alt: Operations per second on one core with Yuneta 7.25.21. timeranger2 appends 226 K, appends with a live reader 192 K, timeranger2 reads 186 K, reads page by page 169 K, the io_uring event loop alone 149 K, the event loop with a timeranger2 append per message 85.4 K, the full gobj stack over TCP 39.2 K, TCP with an append 30.3 K, TLS 30.0 K, TLS with an append 23.7 K, OAuth2 BFF logins 8.7 K.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

| Figure | Benchmark | 7.25.21 |
|--------|-----------|---------|
| Records stored per second, one key-indexed topic | `test_topic_pkey_integer` | 225,883 +- 6,043 |
| The same, with a live reader (an rt list) | `test_topic_pkey_integer` | 191,672 +- 5,799 |
| Records stored per second, one key, 600 000 appends | `perf_timeranger2` `tm_build_appends` | 365,419 +- 10,488 |
| Records read per second, every record of 2 keys, one callback each | `test_topic_pkey_integer_iterator2` | 186,284 +- 4,672 |
| Records read per second, page by page | `test_topic_pkey_integer_iterator5` | 168,516 +- 3,912 |
| Open a store as master, 20 000 md2 files | `perf_timeranger2` | 80.1 ms | - |
| A tm query of one minute of a key (migrated topic) | `perf_timeranger2` | 7.50 ms | - |
| treedb: update a node in memory / saved | `perf_tr_treedb` | 2.31 us / 7.74 us | 1.16 |
| treedb: link or unlink / create / forced delete | `perf_tr_treedb` | 8.68 us / 64.4 us / 69.3 us |
| C_TREEDB: open 40 treedbs, schema unchanged | `perf_c_treedb` | 0.327 s | 0.266 |
| One log line of 300 bytes | `perf_rotatory` | 372 ns |
| One agent audit record / flushed | `perf_rotatory` | 582 ns / 1,230 ns | - |
| Event loop echo, 1 KB messages / with an append | `perf_yev_ping_pong`, `perf_yev_ping_pong2` | 149.4 K / 85.4 K msg/s | - |
| gobj stack, TCP round trips / with an append | `perf_tcp_test4`, `perf_tcp_test5` | 39,231 / 30,273 per s |
| gobj stack, TLS (OpenSSL 3.6.3) round trips / with an append | `perf_tcps_test4`, `perf_tcps_test5` | 29,999 / 23,718 per s |
| OAuth2 BFF logins (HTTP, 5 clients, mock IdP) | `perf_auth_bff` | 8,660 per s |
| Binary size of a yuno, fully static with OpenSSL | `outputs/yunos/*` | 10.2-10.5 MB stripped, +0.6% to +0.9% against 7.25.20 |

## 7.25.20 against 7.25.5

The fifteen releases between the two reports fixed the agent, the file
watcher, the TCP writes, the `SWITCHS` macro and the masking of secrets. None
of them was meant to change speed, and one of them is the largest gain of the
round: since 7.25.7 `SWITCHS` no longer compiles a regular expression each
time a switch is entered (it leaked it on every `return` from a case, commit
`3e8ff0508`). `tr_treedb` switches on the type of every column, so every
treedb write paid a `regcomp(".*")` and a `regfree`. `tr_treedb.c` and
`c_treedb.c` did not change between the two releases.

```{figure} ./_static/perf/perf_change_7.25.20.svg
:alt: The change of the time one operation takes, 7.25.20 against 7.25.5, one bar per figure. Faster: the open of 40 treedbs with an unchanged schema (2.1 times), a saved treedb update (-25%), link or unlink (-20%), the delete of a parent with 200 children (-17%), a treedb update in memory (-16%), appends with a live reader (-11% of time per append, +12.8% appends per second), the first open of 40 treedbs (-8%), a treedb create (-7%). Within noise: every other figure, the appends, the reads, the opens, the tm queries, the audit and log records, the event loop, TCP, TLS and the BFF logins. Nothing slower.
:width: 100%

One bar per figure: the change of the time one operation takes, left of zero
is faster. Blue is faster, grey is within the noise of its rounds. No bar is
red: nothing is slower beyond its noise.
```

| Faster | 7.25.5 | 7.25.20 | Change | Why |
|--------|--------|---------|--------|-----|
| C_TREEDB: open 40 treedbs, schema unchanged | 0.667 s | 0.318 s | x2.1 | `SWITCHS`: the open checks every column of each schema and loads every node through those switches. | 0.266 |
| treedb: update a node and save it | 10.25 us | 7.66 us | -25.2% | `SWITCHS` in the validation of each column. | 4.10 |
| treedb: link or unlink two nodes | 10.85 us | 8.65 us | -20.3% | The same. | 4.70 |
| treedb: forced delete of a parent with 200 children | 2,996 us | 2,478 us | -17.3% | The same. |
| treedb: update a node in memory | 2.76 us | 2.32 us | -16.2% | The same. | 1.16 |
| Appends per second with a live reader | 169,624 | 191,284 | +12.8% | The benchmark's own rt callback switches on the key with `SWITCHS` once per record: the fix seen from a caller. timeranger2's rt path did not change. |
| C_TREEDB: first open of 40 treedbs (seed) | 11.09 s | 10.19 s | -8.1% | `SWITCHS`. |
| treedb: create a node | 69.7 us | 64.9 us | -7.0% | `SWITCHS`. |

Nothing got slower beyond the spread of its rounds. The closest,
`tm_build_appends` (600 000 appends to one key, 1,632 -> 1,691 ms, +3.6%, at
the edge of the spread), runs append code that is the same in both releases:
`timeranger2.c` changed only in its rt-disk rescan. Both releases are built
whole, so the code lands at other addresses, which alone moves an append by up
to 2.5% (measured for 7.25.5). The main append benchmark,
`test_topic_pkey_integer`, 24 rounds, moved +0.3%.

The method: 7.25.5 and 7.25.20 each built whole from their own tree (a git
worktree of the tag for 7.25.5, with the same `.config`, compiler and external
libraries), the two binaries of each benchmark run alternately, the order
flipped every round, with a `sync` and a 3 s pause before each run: 8 rounds,
24 for the three timeranger2 ctest binaries.

## What one machine does with 7.25.20

The 7.25.20 side of the same run: 8 rounds (24 for the ctest binaries), mean of
the rounds, on the machine described below.

```{figure} ./_static/perf/perf_throughput_7.25.20.svg
:alt: Operations per second on one core with Yuneta 7.25.20. timeranger2 appends 227 K, appends with a live reader 191 K, timeranger2 reads 189 K, reads page by page 169 K, the io_uring event loop alone 150 K, the event loop with a timeranger2 append per message 84.3 K, the full gobj stack over TCP 38.2 K, TCP with an append 30.1 K, TLS 27.8 K, TLS with an append 23.3 K, OAuth2 BFF logins 8.3 K.
:width: 100%

Operations per second on one core, as each benchmark counts them.
```

| Figure | Benchmark | 7.25.20 |
|--------|-----------|---------|
| Records stored per second, one key-indexed topic | `test_topic_pkey_integer` | 226,720 +- 4,468 |
| The same, with a live reader (an rt list) | `test_topic_pkey_integer` | 191,284 +- 4,132 |
| Records stored per second, one key, 600 000 appends | `perf_timeranger2` `tm_build_appends` | 355,059 +- 8,509 |
| Records read per second, every record of 2 keys, one callback each | `test_topic_pkey_integer_iterator2` | 188,895 +- 4,283 |
| Records read per second, page by page | `test_topic_pkey_integer_iterator5` | 168,796 +- 3,212 |
| Open a store as master, 20 000 md2 files | `perf_timeranger2` | 78.2 ms | - |
| A tm query of one minute of a key (migrated topic) | `perf_timeranger2` | 7.35 ms | - |
| treedb: update a node in memory / saved | `perf_tr_treedb` | 2.32 us / 7.66 us | 1.16 |
| treedb: link or unlink / create / forced delete | `perf_tr_treedb` | 8.65 us / 64.9 us / 68.5 us |
| C_TREEDB: open 40 treedbs, schema unchanged | `perf_c_treedb` | 0.318 s | 0.266 |
| One log line of 300 bytes | `perf_rotatory` | 375 ns |
| One agent audit record / flushed | `perf_rotatory` | 572 ns / 1,244 ns | - |
| Event loop echo, 1 KB messages / with an append | `perf_yev_ping_pong`, `perf_yev_ping_pong2` | 150.1 K / 84.3 K msg/s | - |
| gobj stack, TCP round trips / with an append | `perf_tcp_test4`, `perf_tcp_test5` | 38,191 / 30,073 per s |
| gobj stack, TLS (OpenSSL 3.6.3) round trips / with an append | `perf_tcps_test4`, `perf_tcps_test5` | 27,849 / 23,271 per s |
| OAuth2 BFF logins (HTTP, 5 clients, mock IdP) | `perf_auth_bff` | 8,347 per s |
| Binary size of a yuno, fully static with OpenSSL | `outputs/yunos/*` | 10.1-10.4 MB stripped, as 7.25.5 (+0.1% to +0.4%) |

## 7.25.5 against 7.25.4

```{figure} ./_static/perf/perf_change_7.25.5.svg
:alt: The change of the time one operation takes, 7.25.5 against 7.25.4, one bar per figure. Faster: the agent audit record (11 times), the audit record with a flush (5.2 times), the open of 40 treedbs with an unchanged schema (2.8 times), a migrated tm query (-42%), a treedb update in memory (-26%), a master open (-13%), a saved treedb update (-8%), the delete of a parent with 200 children (-6%). Within noise: the appends, the links, the creates, the reopen, the event loop and the TCP echo. Slower, by decision: the create of a topic (33 times), a topic_version change (136 times), a tm query on a topic not yet migrated (31 times), a publish to 100 subscribers with __global__ (2.1 times at 250 bytes, +27% at 20 KB), a replica open (+19%), the first open and the newer-schema open of a treedb (+10% and +9%), a forced delete (+1.8%).
:width: 100%

One bar per figure: the change of the time one operation takes (a rate is
turned into time per operation), left of zero is faster. Blue is faster, grey
is within the noise of its rounds, red is slower and kept by decision.
```

The prices of 7.25.5, and what each one buys:

| Slower | By | Why |
|--------|----|-----|
| Create a topic (timeranger2) | 3.6 -> 118.9 ms for 10 | 2 fsyncs per topic: a power cut never leaves a topic whose files are not on disk. |
| Change a `topic_version` | 1.7 -> 231.5 ms for 10 | 4 fsyncs per change: never a new `topic_version` over a `topic_cols.json` that is not on disk. |
| A tm query on a topic of 7.25.4 or earlier | 12.7 -> 391.6 ms | Until `mark-tm-order` migrates the topic (19 ms, once): the old topic does not say that its tm order holds. After the migration the query takes 7.4 ms. (From 7.26.0 the tm markers and `mark-tm-order` are gone: a tm query is a filter on every row again. With 7.26.0's block reads and once-parsed condition it takes ~12.8 ms on the benchmark's store, where a topic marked by 7.25.5..7.25.22 took 7.5 ms.) |
| Open a store as a replica | 89.7 -> 106.5 ms | One more `stat()` per md2 file: a replica looks for the order markers after reading each file, so it cannot miss one the master writes during the open. |
| C_TREEDB: first open, newer schema | +10%, +9% | The record of the projection in progress, written whole with its fsyncs: a crash in the middle is finished at the next open. |
| Publish with `__global__` or `__local__` | +0.23 us a delivery | Each such subscription gets its own `kw_twin()` of the event, so a peer's subscription cannot change the event of every later subscriber. Every remote (`C_IEVENT_SRV`) subscription carries `__global__`. |
| treedb forced delete | +1.8% (~1 us) | The delete holds its events and keeps the column that lets a refused delete change nothing. |
| The agent audit record, built | +2-3% | Names are judged with their JSON escapes decoded, and a write-attr is looked for in every string: no secret reaches the audit file. |

Every A/B of 7.25.5, change by change, with its rounds and spread, is in
[`performance/c/README.md`](https://github.com/artgins/yunetas/blob/7.48.1/performance/c/README.md)
and in the [CHANGELOG](CHANGELOG.md) ("Performance, against 7.25.4").

## What one machine does with 7.25.5

Measured at tag time on the build of 7.25.5: 5 rounds (3 for `perf_c_treedb`
and `perf_auth_bff`), mean of the rounds. One process. The event loop runs on
one core, and Yuneta scales by running one yuno per core.

```{figure} ./_static/perf/perf_throughput_7.25.5.svg
:alt: Operations per second on one core with Yuneta 7.25.5. timeranger2 appends 224 K, appends with a live reader 167 K, timeranger2 reads 188 K, reads page by page 165 K, the io_uring event loop alone 150 K, the event loop with a timeranger2 append per message 84.9 K, the full gobj stack over TCP 38.6 K, TCP with an append 29.7 K, TLS 29.2 K, TLS with an append 23.4 K, OAuth2 BFF logins 8.4 K.
:width: 100%

Operations per second on one core, as each benchmark counts them: a record
stored or read, a message echoed, a round trip, a login.
```

| Figure | Benchmark | 7.25.5 |
|--------|-----------|--------|
| Records stored per second, one key-indexed topic | `test_topic_pkey_integer` | 224,455 +- 2,585 |
| The same, with a live reader (an rt list) | `test_topic_pkey_integer` | 166,654 +- 1,748 |
| Records stored per second, one key, 600 000 appends | `perf_timeranger2` `tm_build_appends` | 365,459 +- 5,836 |
| Records read per second, every record of 2 keys, one callback each | `test_topic_pkey_integer_iterator2` | 187,914 +- 3,379 |
| Records read per second, page by page | `test_topic_pkey_integer_iterator5` | 165,301 +- 1,971 |
| Open a store as master, 20 000 md2 files | `perf_timeranger2` | 79.8 ms | - |
| A tm query of one minute of a key (migrated topic) | `perf_timeranger2` | 7.2 ms | - |
| treedb: update a node in memory / saved | `perf_tr_treedb` | 2.76 us / 10.37 us | 1.16 |
| treedb: link or unlink / create / forced delete | `perf_tr_treedb` | 11.02 us / 71.0 us / 69.2 us |
| C_TREEDB: open 40 treedbs, schema unchanged | `perf_c_treedb` | 0.649 s | 0.266 |
| One log line of 300 bytes | `perf_rotatory` | 381 ns |
| One agent audit record / flushed | `perf_rotatory` | 570 ns / 1,263 ns | - |
| Event loop echo, 1 KB messages / with an append | `perf_yev_ping_pong`, `perf_yev_ping_pong2` | 149.6 K / 84.9 K msg/s | - |
| gobj stack, TCP round trips / with an append | `perf_tcp_test4`, `perf_tcp_test5` | 38,587 / 29,699 per s |
| gobj stack, TLS (OpenSSL 3.6.3) round trips / with an append | `perf_tcps_test4`, `perf_tcps_test5` | 29,166 / 23,363 per s |
| OAuth2 BFF logins (HTTP, 5 clients, mock IdP) | `perf_auth_bff` | 8,446 per s |
| Binary size of a yuno, fully static with OpenSSL | `outputs/yunos/*` | 10.1-10.4 MB stripped, 33.9-34.7 MB with debug information |

TLS with OpenSSL costs 24% of the round trips of plain TCP through the gobj
stack (29,166 against 38,587). mbedTLS is not built on the measuring machine,
so its figures are not in the report.

## How the figures are measured

- **The machine.** One laptop, the same for every report until a report says
  otherwise: an Acer Nitro AN517-53 with an 11th Gen Intel Core i7-11370H
  (4 cores, 8 threads, up to 4.8 GHz), 31 GiB of RAM, a Samsung 990 PRO NVMe
  with ext4, Linux 7.0.0-34-generic, Ubuntu 26.04.1 LTS, glibc 2.43, gcc 15.2.0.
  Absolute figures compare only between reports of the same machine.
- **The build.** RelWithDebInfo (`-O2 -g`), gcc, fully static, OpenSSL, with
  `CONFIG_DEBUG_TRACK_MEMORY` on (every allocation is tracked).
- **A/B.** The module of the old release is compiled with the headers of the
  new one and linked before the same libraries. The two binaries run
  alternately, with a `sync` and a pause before each run. For timeranger2 the
  modules are padded to one size and linked four times at four addresses,
  because the address of the libraries alone moves an append by up to 2.5%.
  That is the A/B of 7.25.5. The A/B of 7.25.20 and of 7.25.21 builds each
  release whole from its own tree and runs the two binaries alternately, the order flipped every
  round: simpler, and blind to a change under ~2.5% on an append, which it says
  where it matters.
- **Pinned.** From 7.30.0 on, each binary runs pinned to one CPU with `taskset`.
- **Tag time.** The benchmarks of `performance/c/`, in rounds, on the build of
  the release.

The benchmarks themselves are described in [Benchmarks & Stress Tests](benchmarks.md).
