"""Draws docs/market_making.png from the sweep data.

    ./build/mm_sim sweep spread  --sessions 400 > docs/data/spread.csv
    ./build/mm_sim sweep latency --sessions 400 > docs/data/latency.csv
    python3 scripts/plot_sim.py
"""

import csv
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

DOCS = Path(__file__).resolve().parent.parent / "docs"
INK, MUTED, GRID, AXIS = "#191919", "#666666", "#e7e7e7", "#c2c2c2"
SERIES = {  # strategy: (label, colour)
    "skew": ("Inventory skew", "#257de0"),
    "avellaneda-stoikov": ("Avellaneda-Stoikov", "#f47230"),
    "fixed": ("Fixed spread", "#00b894"),
}


def rows(name):
    with open(DOCS / "data" / f"{name}.csv") as f:
        return list(csv.DictReader(f))


def style(ax, title, xlabel):
    ax.set_title(title, loc="left", fontsize=11, color=INK, pad=12, fontweight="semibold")
    ax.set_xlabel(xlabel, color=MUTED, fontsize=9)
    ax.set_ylabel("Mean P&L per session (tick-shares)", color=MUTED, fontsize=9)
    ax.tick_params(colors=MUTED, labelsize=9, length=0)
    ax.grid(axis="y", color=GRID, linewidth=1)
    ax.set_axisbelow(True)
    ax.axhline(0, color=AXIS, linewidth=1.2, zorder=1)
    for side in ("top", "right", "left", "bottom"):
        ax.spines[side].set_visible(False)
    ax.yaxis.set_major_formatter(lambda v, _: f"{v:,.0f}")


def line(ax, x, data, colour):
    y = [float(r["mean_pnl"]) for r in data]
    err = [1.96 * float(r["se"]) for r in data]
    ax.fill_between(x, [a - e for a, e in zip(y, err)], [a + e for a, e in zip(y, err)],
                    color=colour, alpha=0.12, linewidth=0)
    ax.plot(x, y, color=colour, linewidth=2, marker="o", markersize=7,
            markeredgecolor="white", markeredgewidth=1.5, zorder=3)
    return y


plt.rcParams["font.family"] = ["Helvetica Neue", "Arial", "Liberation Sans", "DejaVu Sans"]
fig, (left, right) = plt.subplots(1, 2, figsize=(11, 4.3), dpi=180, facecolor="white")

data = rows("spread")
x = [float(r["x"]) for r in data]
y = line(left, x, data, SERIES["skew"][1])
style(left, "Too tight gets picked off, too wide never trades",
      "Half spread quoted by the skew strategy (ticks)")
best = max(range(len(y)), key=y.__getitem__)
left.annotate(f"{y[best]:,.0f}", (x[best], y[best]), xytext=(9, 2), textcoords="offset points",
              color=INK, fontsize=9)
left.set_ylim(top=5600)

data = [r for r in rows("latency") if float(r["x"]) <= 200]
ticks = sorted({float(r["x"]) for r in data})
for key, (label, colour) in SERIES.items():
    series = [r for r in data if r["strategy"] == key]
    y = line(right, range(len(ticks)), series, colour)
    right.annotate(label, (0, y[0]), xytext=(0, 9), textcoords="offset points", color=INK,
                   fontsize=9)
right.set_xticks(range(len(ticks)), [f"{t:g}" for t in ticks])
right.set_ylim(top=5600)
style(right, "Slower quotes cost every strategy money", "One-way latency (ms, not to scale)")

fig.tight_layout(w_pad=3)
fig.savefig(DOCS / "market_making.png")
