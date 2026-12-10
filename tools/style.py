"""One look for every figure the scripts produce."""

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import LinearSegmentedColormap

SURFACE = "#fcfcfb"
INK = "#0b0b0b"
INK_SECONDARY = "#52514e"
GRID = "#e4e3df"
NEUTRAL = "#d9d8d3"       # cells that are not a result (baseline already overloaded)
BLUE = "#2a78d6"          # series 1: run A, the undisturbed baseline
ORANGE = "#eb6834"        # series 2: run B, the run that was shocked

# Sequential, one hue, light to dark: the share of seeds that got stuck.
STUCK = LinearSegmentedColormap.from_list(
    "stuck", ["#eef4fc", "#cde2fb", "#86b6ef", "#3987e5", "#1c5cab", "#0d366b"])

plt.rcParams.update({
    "figure.facecolor": SURFACE,
    "axes.facecolor": SURFACE,
    "savefig.facecolor": SURFACE,
    "font.size": 10,
    "text.color": INK,
    "axes.labelcolor": INK_SECONDARY,
    "axes.edgecolor": GRID,
    "axes.titlesize": 11,
    "axes.titleweight": "bold",
    "axes.titlelocation": "left",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "xtick.color": INK_SECONDARY,
    "ytick.color": INK_SECONDARY,
    "grid.color": GRID,
    "lines.linewidth": 2,
    "legend.frameon": False,
})
