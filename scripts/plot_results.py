"""Draws docs/figures/*.png from the CSV files in results/."""
import csv

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyArrowPatch, Rectangle

INK, MUTED, GRID = "#191919", "#666666", "#e6e6e6"
BLUE, ORANGE, AQUA, PALE = "#257de0", "#f47230", "#00b894", "#b8bec6"
plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "text.color": INK, "axes.labelcolor": MUTED,
                     "xtick.color": MUTED, "ytick.color": INK, "axes.edgecolor": GRID, "axes.spines.top": False,
                     "axes.spines.right": False, "figure.facecolor": "white", "savefig.dpi": 150})
WIN = "results/windows-gcc8/"


def rows(path):
    return list(csv.DictReader(open(path)))


def save(fig, name):
    fig.savefig(f"docs/figures/{name}.png", bbox_inches="tight", metadata={"Software": None})
    plt.close(fig)


def compression():
    ext, own = rows("results/external_compressors.csv"), rows(WIN + "compression.csv")
    fig, axes = plt.subplots(1, 2, figsize=(11, 4.2))
    for ax, ds, title in zip(axes, ("HDFS", "synthetic"), ("HDFS log, 14.6 MB", "Synthetic service log, 27.7 MB")):
        items = [(r["compressor"], float(r["ratio"]), PALE) for r in ext
                 if r["dataset"] == ds and r["compressor"] in ("gzip -9", "zstd -19", "xz -9e")]
        names = {"text + LZ77/Huffman": "own codec on plain text", "columns only": "columns", "columns + typed": "columns, typed",
                 "columns + shared": "columns, shared values", "columns + typed + shared": "columns, typed and shared"}
        items += [(names[r["layout"]], float(r["ratio"]), BLUE if r["layout"].count("+") == 2 else "#9dc8f7")
                  for r in own if r["dataset"] == ds]
        ax.barh([i[0] for i in items], [i[1] for i in items], color=[i[2] for i in items], height=0.62)
        for y, i in enumerate(items):
            ax.text(i[1], y, f" {i[1]:.1f}x", va="center", fontsize=9)
        ax.invert_yaxis()
        ax.set_title(title, loc="left", fontsize=11)
        ax.set_xlabel("compression ratio, raw size / compressed size (no index)")
        ax.tick_params(length=0)
        ax.set_xlim(0, max(i[1] for i in items) * 1.13)
    fig.tight_layout(w_pad=3)
    save(fig, "compression_ratio")


def scaling():
    d = rows(WIN + "scaling.csv")
    x = [float(r["raw_mb"]) for r in d]
    fig, ax = plt.subplots(figsize=(8, 4.4))
    for key, color, label in (("unpack_scan_us", ORANGE, "unpack everything, then scan"),
                              ("raw_scan_us", AQUA, "scan uncompressed text in memory"),
                              ("archive_us", BLUE, "logarc archive search")):
        y = [float(r[key]) / 1000 for r in d]
        ax.plot(x, y, color=color, lw=2, marker="o", ms=7, mec="white", mew=1.5)
        ax.text(x[-1] * 1.08, y[-1], f"{label}\n{y[-1]:.1f} ms", va="center", fontsize=9)
    ax.set_xscale("log", base=2)
    ax.set_yscale("log")
    ax.set_xticks(x, [f"{v:g}" for v in x])
    ax.set_yticks([5, 10, 50, 100, 500], ["5", "10", "50", "100", "500"])
    ax.minorticks_off()
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.set_xlabel("log size, MB")
    ax.set_ylabel("median time per identifier lookup, ms (log scale)")
    ax.set_xlim(6, 320)
    save(fig, "search_scaling")


def indexes():
    d = [r for r in rows(WIN + "index.csv") if r["dataset"] == "HDFS"]
    kinds = ["none", "token-bloom", "token-xor", "token-inverted", "gram-xor"]
    fig, axes = plt.subplots(1, 4, figsize=(12, 3.1), sharey=True)
    get = lambda k, c, f: float(next(r for r in d if r["index"] == k and r["query_class"] == c)[f])
    panels = [("Archive ratio (higher is better)", [get(k, "identifier present", "ratio") for k in kinds], "{:.1f}x")]
    for c in ("identifier present", "identifier absent", "identifier fragment"):
        panels.append((f"{c.capitalize()}, median ms", [get(k, c, "median_us") / 1000 for k in kinds], "{:.2g}"))
    for ax, (title, vals, f) in zip(axes, panels):
        ax.barh(kinds, vals, color=BLUE, height=0.6)
        for y, v in enumerate(vals):
            ax.text(v, y, " " + f.format(v), va="center", fontsize=9)
        ax.set_title(title, loc="left", fontsize=9.5)
        ax.set_xlim(0, max(vals) * 1.25)
        ax.tick_params(length=0)
        ax.set_xticks([])
        ax.spines["bottom"].set_visible(False)
    axes[0].invert_yaxis()
    fig.tight_layout(w_pad=2)
    save(fig, "index_tradeoffs")


def block_size():
    d = rows(WIN + "block_size.csv")
    x = [int(r["lines_per_block"]) for r in d]
    fig, axes = plt.subplots(1, 2, figsize=(10, 3.6))
    for ax, key, scale, title in ((axes[0], "ratio", 1, "Compression ratio"), (axes[1], "present_median_us", 1000, "Median lookup, ms")):
        y = [float(r[key]) / scale for r in d]
        ax.plot(x, y, color=BLUE, lw=2, marker="o", ms=7, mec="white", mew=1.5)
        for a, b in zip(x, y):
            ax.annotate(f"{b:.1f}", (a, b), (0, 8), textcoords="offset points", ha="center", fontsize=8.5)
        ax.set_xscale("log", base=2)
        ax.set_xticks(x, [f"{v // 1024}K" for v in x])
        ax.minorticks_off()
        ax.set_ylim(0, max(y) * 1.18)
        ax.grid(axis="y", color=GRID, lw=0.8)
        ax.set_title(title, loc="left", fontsize=11)
        ax.set_xlabel("lines per block")
    fig.tight_layout(w_pad=3)
    save(fig, "block_size")


def box(ax, x, y, w, h, text, fill="white", size=9, bold=False):
    ax.add_patch(Rectangle((x, y), w, h, fc=fill, ec=MUTED, lw=1))
    ax.text(x + w / 2, y + h / 2, text, ha="center", va="center", fontsize=size, weight="bold" if bold else "normal")


def arrow(ax, a, b):
    ax.add_patch(FancyArrowPatch(a, b, arrowstyle="-|>", mutation_scale=11, color=MUTED, lw=1.1))


def architecture():
    fig, ax = plt.subplots(figsize=(12, 5.6))
    ax.set_xlim(0, 120)
    ax.set_ylim(0, 56)
    ax.axis("off")
    ax.text(0, 54, "Write path (one block of 16,384 lines at a time)", weight="bold")
    steps = [("log text", ""), ("line parser", "template +\nvariable tokens"), ("group by template", "one column per\nvariable slot"),
             ("column encoder", "picks smallest of\nfive encodings"), ("LZ77 + Huffman", "one stream per\ntemplate group"), ("archive file", "")]
    for i, (a, b) in enumerate(steps):
        x = i * 20.4
        box(ax, x, 41, 16, 9, a + ("\n" if b else "") + b, "#e8f1fc" if 0 < i < 5 else "white", 8)
        if i:
            arrow(ax, (x - 4.4, 45.5), (x, 45.5))
    box(ax, 40.8, 30, 36.4, 6.5, "block index over variable tokens\n(Bloom, xor, inverted or 6-gram)", "#fdeee4", 8)
    arrow(ax, (28.4, 41), (40.8, 34))
    arrow(ax, (77.2, 34), (102, 41))
    ax.text(0, 24, "Archive layout, drawn to scale for the HDFS log (512,884 bytes)", weight="bold")
    parts = [("columns", 331014, "#9dc8f7"), ("shared values", 104448, "#cce3fd"), ("index", 55280, "#f8c7a8"), ("row map", 19856, PALE), ("", 2286, INK)]
    x = 0.0
    for n, b, c in parts:
        w = 118 * b / 512884
        ax.add_patch(Rectangle((x, 14), w, 7, fc=c, ec="white", lw=1.5))
        if n:
            ax.text(x + w / 2, 17.5 if n != "row map" else 11.8, f"{n}\n{100 * b / 512884:.1f}%" if n != "row map" else f"{n} {100 * b / 512884:.1f}%", ha="center", va="center", fontsize=8.5)
        x += w
    ax.text(118, 9, "footer 0.4%: templates, slot statistics,\nblock directory, checksums", ha="right", va="center", fontsize=8.5)
    ax.text(0, 5, "Segments are stored per block in the file; the bar sums them by kind.", fontsize=8.5, color=MUTED)
    save(fig, "architecture")


def query_plan():
    fig, ax = plt.subplots(figsize=(11, 4.6))
    ax.axis("off")
    ax.set_xlim(0, 110)
    ax.set_ylim(0, 50)
    ax.text(0, 48, "search blk_668369363770234196 --word", family="DejaVu Sans Mono", fontsize=10, weight="bold")
    stages = [("1  Template matcher", "NFA over each template; footer only", 27, 31, "templates can match"),
              ("2  Block directory", "drop blocks holding none of those templates", 7, 7, "blocks remain"),
              ("3  Xor filter", "drop blocks that cannot hold the token", 1, 7, "blocks remain"),
              ("4  Column decode", "decompress candidate groups, rebuild lines", 16384, 104815, "lines rebuilt"),
              ("5  Exact match", "verify text, restore row order", 13, 104815, "lines returned")]
    for i, (t, sub, n, total, unit) in enumerate(stages):
        y = 38 - i * 8.6
        ax.text(0, y + 3.4, t, fontsize=10, weight="bold", va="center")
        ax.text(0, y + 0.6, sub, fontsize=8.5, color=MUTED, va="center")
        ax.add_patch(Rectangle((44, y), 38, 4.4, fc="#eef0f3", ec="none"))
        ax.add_patch(Rectangle((44, y), max(38 * n / total, 0.25), 4.4, fc=BLUE, ec="none"))
        ax.text(84, y + 2.2, f"{n:,} of {total:,} {unit}", fontsize=9, va="center")
    save(fig, "query_plan")


for draw in (compression, scaling, indexes, block_size, architecture, query_plan):
    draw()
