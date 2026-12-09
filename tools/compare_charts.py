#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Render report-page SVG charts from an ant_compare summary.json.

Usage:
    python tools/compare_charts.py <summary.json> [--out DIR] [--rig RIG.toml]
        [--scan-json PATH --scan-sim-numbers 53900,53901,...]
        [--commit SHA] [--date YYYY-MM-DD]

Writes one self-contained SVG per chart (inline attributes, system sans, no
external fonts, CSS or script) into DIR (default: <summary dir>/charts/):

    loss_vs_count.svg  loss against the number of sensors tracked at once
    scan.svg           scan sightings/s and time to first sighting per open
    usb_latency.svg    USB round trip p50 / p99
    acked.svg          acked-transfer failure rate per round
    acquire.svg        time to acquire, median and IQR per round
    sensitivity.svg    loss against transmitter power (ladder rounds)
    capacity.svg       channels and networks per receiver (identity)

and prints one line per chart: the path written, or `skipped <chart>:
<reason>` when the summary lacks that chart's data. Exit status is 0 either
way.

The never-fake rule: a chart plots only what the summary (or the scan JSON)
recorded. Nothing is interpolated, smoothed, invented or zero-filled; a
receiver or window that looks bad is never dropped; a missed acquisition or
sighting is drawn as a miss, never as a number; a receiver that cannot run a
point (too few channels) is drawn as "not supported", never as a gap or a
zero. Missing data skips the chart. Every data mark carries its exact value
in a <title> child (and a data-value attribute) so it can be checked.

Statistics come from tools/ant_compare.py (Wilson intervals, loss_vs_count,
scan_metrics, load_rig); this module only draws.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from xml.sax.saxutils import escape, quoteattr

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import ant_compare  # noqa: E402
import ant_scan_rate  # noqa: E402

# ---------------------------------------------------------------------------
# Look: light surface, system sans, recessive chrome. The reference is
# neutral grey; RadiANT boards are shades of one blue (validated with the
# dataviz palette checker: adjacent CVD dE >= 17, normal-vision dE >= 17;
# the two light shades sit under 3:1, so every mark is also named by a row
# label or legend entry and carries a marker shape).
# ---------------------------------------------------------------------------

WIDTH = 720
PAD = 24
FONT = "system-ui, -apple-system, 'Segoe UI', sans-serif"
SURFACE, INK, INK2 = "#ffffff", "#191919", "#666666"
GRID, AXIS = "#e7e7e7", "#c2c2c2"
REF_COLOR = "#737373"
OTHER_COLOR = "#a3a3a3"
BLUES = ["#0e3d7e", "#519ced", "#1b64be", "#84b9f3"]
BOARD_SHAPES = ["circle", "diamond", "triangle", "triangle_down",
                "circle", "diamond"]
FOOT = "Same transmitter, same window, fixed placement"


class Skip(Exception):
    """A chart whose data is absent: reported, never drawn."""


# ---------------------------------------------------------------------------
# A tiny SVG builder
# ---------------------------------------------------------------------------

def _val(v) -> str:
    if isinstance(v, float):
        return f"{v:.2f}".rstrip("0").rstrip(".")
    return str(v)


def el(tag: str, children: str = "", title: str | None = None,
       **attrs) -> str:
    """One element. Attribute names: trailing _ dropped, _ becomes -."""
    a = "".join(f" {k.rstrip('_').replace('_', '-')}={quoteattr(_val(v))}"
                for k, v in attrs.items() if v is not None)
    inner = (f"<title>{escape(title)}</title>" if title else "") + children
    return f"<{tag}{a}>{inner}</{tag}>" if inner else f"<{tag}{a}/>"


def tw(text: str, size: float, bold: bool = False) -> float:
    """Estimated rendered width of `text` in the system sans."""
    return len(text) * size * (0.5 if bold else 0.47)


def wrap(text: str, size: float, width: float, bold: bool = False
         ) -> list[str]:
    lines, cur = [], ""
    for word in text.split(" "):
        trial = f"{cur} {word}".strip()
        if cur and tw(trial, size, bold) > width:
            lines.append(cur)
            cur = word
        else:
            cur = trial
    return lines + [cur] if cur else lines


class Svg:
    def __init__(self, title: str):
        self.title = title
        self.parts: list[str] = []

    def add(self, *items: str):
        self.parts.extend(items)

    def text(self, x, y, s, size=12, fill=INK, anchor="start", weight=None,
             title=None, **kw):
        self.add(el("text", escape(str(s)), title=title, x=float(x),
                    y=float(y), font_size=size, fill=fill,
                    text_anchor=None if anchor == "start" else anchor,
                    font_weight=weight, **kw))

    def line(self, x1, y1, x2, y2, stroke=GRID, width=1, **kw):
        self.add(el("line", x1=float(x1), y1=float(y1), x2=float(x2),
                    y2=float(y2), stroke=stroke, stroke_width=width, **kw))

    def render(self, height: float, desc: str = "") -> str:
        h = int(math.ceil(height))
        head = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" '
                f'height="{h}" viewBox="0 0 {WIDTH} {h}" role="img" '
                f'aria-labelledby="chart-title chart-desc" '
                f'font-family={quoteattr(FONT)}>')
        return "".join([
            head,
            el("title", escape(self.title), id="chart-title"),
            el("desc", escape(desc or self.title), id="chart-desc"),
            el("rect", x=0, y=0, width=WIDTH, height=h, fill=SURFACE),
            *self.parts, "</svg>\n"])


def marker(shape: str, x: float, y: float, color: str, r: float = 4.5,
           title: str | None = None, hollow: bool = False, **data) -> str:
    """A data marker with a 2px surface ring (or a hollow outline)."""
    fill, stroke, sw = ((SURFACE, color, 1.8) if hollow
                        else (color, SURFACE, 2))
    common = dict(fill=fill, stroke=stroke, stroke_width=sw, title=title,
                  **data)
    if shape == "square":
        s = r * 0.9
        return el("rect", x=x - s, y=y - s, width=2 * s, height=2 * s,
                  rx=1, **common)
    pts = {"diamond": [(0, -1.25), (1.1, 0), (0, 1.25), (-1.1, 0)],
           "triangle": [(0, -1.25), (1.15, 0.85), (-1.15, 0.85)],
           "triangle_down": [(0, 1.25), (1.15, -0.85), (-1.15, -0.85)]}
    if shape in pts:
        p = " ".join(f"{x + dx * r:.2f},{y + dy * r:.2f}"
                     for dx, dy in pts[shape])
        return el("polygon", points=p, **common)
    return el("circle", cx=float(x), cy=float(y), r=r, **common)


def hbar(x0: float, x1: float, yc: float, h: float, color: str,
         title: str, **data) -> str:
    """Horizontal bar: square at the baseline, 4px rounded data end."""
    r = max(0.0, min(4.0, (x1 - x0) / 2, h / 2))
    y0, y1 = yc - h / 2, yc + h / 2
    d = (f"M{x0:.2f},{y0:.2f} H{x1 - r:.2f} "
         f"A{r:.2f},{r:.2f} 0 0 1 {x1:.2f},{y0 + r:.2f} V{y1 - r:.2f} "
         f"A{r:.2f},{r:.2f} 0 0 1 {x1 - r:.2f},{y1:.2f} H{x0:.2f} Z")
    return el("path", d=d, fill=color, title=title, **data)


# ---------------------------------------------------------------------------
# Scales and number formats
# ---------------------------------------------------------------------------

def linear(d0: float, d1: float, r0: float, r1: float):
    span = (d1 - d0) or 1.0
    return lambda v: r0 + (v - d0) * (r1 - r0) / span


def nice_ticks(hi: float, lo: float = 0.0, n: int = 5) -> list[float]:
    if not hi > lo:
        hi = lo + 1.0
    raw = (hi - lo) / n
    mag = 10 ** math.floor(math.log10(raw))
    step = next(m * mag for m in (1, 2, 2.5, 5, 10) if m * mag >= raw)
    first = math.floor(lo / step + 1e-9) * step
    last = math.ceil(hi / step - 1e-9) * step
    return [round(first + i * step, 10)
            for i in range(int(round((last - first) / step)) + 1)]


def tick_fmt(v: float) -> str:
    return f"{v:.3f}".rstrip("0").rstrip(".")


def num(v: float) -> str:
    """Display figure: about two significant digits, never sci notation."""
    a = abs(v)
    if a == 0:
        return "0"
    if a < 0.995:
        return f"{v:.2f}"
    if a < 9.95:
        return f"{v:.1f}"
    return f"{v:.0f}"


def finite(v) -> bool:
    return isinstance(v, (int, float)) and math.isfinite(v)


def span(values: list[float], unit: str) -> str | None:
    vals = [v for v in values if finite(v)]
    if not vals:
        return None
    lo, hi = num(min(vals)), num(max(vals))
    return f"{lo}{unit}" if lo == hi else f"{lo}–{hi}{unit}"


# ---------------------------------------------------------------------------
# Context: who is who, in which order, in which colour
# ---------------------------------------------------------------------------

class Ctx:
    def __init__(self, summary: dict, rig=None, commit: str | None = None,
                 date: str | None = None):
        self.summary = summary
        devices = summary.get("devices") or {}
        identity = summary.get("identity") or {}
        if devices:
            order = list(devices)
            stack = {n: (d or {}).get("stack") for n, d in devices.items()}
        elif rig is not None:
            order = list(rig.devices)
            stack = {n: d.stack for n, d in rig.devices.items()}
        else:
            order = list(identity)
            stack = {n: (v or {}).get("stack") for n, v in identity.items()}
        ref = summary.get("reference")
        if not ref:
            ref = next((n for n in order if stack.get(n) == "reference"),
                       None)
        self.reference = ref
        self.order = ([ref] if ref else []) + [n for n in order if n != ref]
        self.stack = stack
        if ref:
            self.stack.setdefault(ref, "reference")
        self.colors: dict[str, str] = {}
        self.shapes: dict[str, str] = {}
        boards = [n for n in self.order if self.stack.get(n) == "radiant"]
        for i, n in enumerate(boards):
            self.colors[n] = BLUES[i % len(BLUES)]
            self.shapes[n] = BOARD_SHAPES[i % len(BOARD_SHAPES)]
        if ref:
            self.colors[ref], self.shapes[ref] = REF_COLOR, "square"
        meta = summary.get("meta") or {}
        self.commit = commit or meta.get("commit") or "commit unknown"
        self.date = (date or meta.get("date")
                     or (summary.get("generated") or "")[:10]
                     or "date unknown")

    def sort(self, names) -> list[str]:
        names = list(names)
        known = [n for n in self.order if n in names]
        return known + [n for n in names if n not in known]

    def color(self, name: str) -> str:
        return self.colors.get(name, OTHER_COLOR)

    def shape(self, name: str) -> str:
        return self.shapes.get(name, "circle")

    def is_board(self, name: str) -> bool:
        return self.stack.get(name) == "radiant"

    def footnote(self, extra: str = "", measured: bool = True) -> str:
        """`measured=False` drops the same-window line, for a chart that
        shows what a device reports rather than an on-air measurement."""
        parts = (([FOOT] if measured else []) + [self.date, self.commit]
                 + ([extra] if extra else []))
        return " · ".join(parts)

    def versus(self, prefix: str, values: dict[str, float], unit: str
               ) -> str:
        """'<prefix>: Garmin 3.7 %, RadiANT 0.48–2.2 %' - numbers only."""
        bits = []
        if self.reference and finite(values.get(self.reference)):
            bits.append(f"{self.reference} {num(values[self.reference])}"
                        f"{unit}")
        boards = span([v for n, v in values.items() if self.is_board(n)],
                      unit)
        if boards:
            bits.append(f"RadiANT {boards}")
        return f"{prefix}: {', '.join(bits)}" if bits else prefix


# ---------------------------------------------------------------------------
# Shared layout pieces
# ---------------------------------------------------------------------------

def header(svg: Svg, title: str, subtitle: str = "") -> float:
    y = 30.0
    for line in wrap(title, 17, WIDTH - 2 * PAD, bold=True):
        svg.text(PAD, y, line, 17, INK, weight=600)
        y += 22
    for line in wrap(subtitle, 12, WIDTH - 2 * PAD) if subtitle else []:
        svg.text(PAD, y, line, 12, INK2)
        y += 16
    return y + 8


def footer(svg: Svg, y: float, text: str) -> float:
    y += 20
    for line in wrap(text, 11, WIDTH - 2 * PAD):
        svg.text(PAD, y, line, 11, INK2)
        y += 15
    return y + 6


def legend(svg: Svg, ctx: Ctx, names: list[str], y: float) -> float:
    x = PAD
    for n in names:
        w = 30 + tw(n, 12) + 20
        if x + w > WIDTH - PAD:
            x, y = PAD, y + 20
        svg.line(x, y, x + 20, y, ctx.color(n), 2)
        svg.add(marker(ctx.shape(n), x + 10, y, ctx.color(n), r=4))
        svg.text(x + 26, y + 4, n, 12, INK2)
        x += w
    return y + 22


def x_axis(svg: Svg, sx, ticks: list[float], y_top: float, y_bot: float,
           label: str = "", fmt=tick_fmt) -> float:
    """Vertical hairline grid with tick labels under it; returns next y."""
    for t in ticks:
        svg.line(sx(t), y_top, sx(t), y_bot, GRID)
        svg.text(sx(t), y_bot + 15, fmt(t), 11, INK2, "middle")
    if label:
        svg.text((sx(ticks[0]) + sx(ticks[-1])) / 2, y_bot + 32, label, 11,
                 INK2, "middle")
        return y_bot + 38
    return y_bot + 22


def y_axis(svg: Svg, sy, ticks: list[float], x0: float, x1: float,
           label: str = "", fmt=tick_fmt):
    for t in ticks:
        svg.line(x0, sy(t), x1, sy(t), GRID if t else AXIS)
        svg.text(x0 - 8, sy(t) + 4, fmt(t), 11, INK2, "end")
    if label:
        svg.text(x0 - 8, sy(ticks[-1]) - 14, label, 11, INK2)


def label_width(names: list[str]) -> float:
    return max([90.0] + [tw(n, 12) + 20 for n in names])


def whisker(a: float, b: float, at: float, color: str,
            vertical: bool = False) -> list[str]:
    """An interval from a to b (pixels) with end caps, across `at`."""
    if b - a < 0.5:
        return []
    segs = [(a, at, b, at), (a, at - 4, a, at + 4), (b, at - 4, b, at + 4)]
    if vertical:
        segs = [(y1, x1, y2, x2) for x1, y1, x2, y2 in segs]
    return [el("line", x1=x1, y1=y1, x2=x2, y2=y2, stroke=color,
               stroke_width=1.5) for x1, y1, x2, y2 in segs]


def round_label(rnd: dict) -> str:
    tx = ", ".join(rnd.get("transmitters") or [])
    return f"Round {rnd.get('round')}" + (f" · {tx} transmits" if tx else "")


# ---------------------------------------------------------------------------
# (a) loss vs count
# ---------------------------------------------------------------------------

def chart_loss_vs_count(ctx: Ctx) -> str:
    s = ctx.summary
    lvc = s.get("loss_vs_count")
    if not lvc:
        lvc = ant_compare.loss_vs_count(s.get("records") or [])
    if not lvc:
        raise Skip("no loss, multi or ramp windows with sent counts")
    names = ctx.sort(lvc)
    counts = sorted({row["count"] for rows in lvc.values() for row in rows})
    measured = {n: [r for r in lvc[n] if not r.get("capacity_limited")]
                for n in names}
    capped = {n: [r for r in lvc[n] if r.get("capacity_limited")]
              for n in names}
    if not any(measured.values()):
        raise Skip("no receiver has a measured loss point")

    ref = ctx.reference
    top_ref = max((r["count"] for r in measured.get(ref, [])), default=None)
    pick = top_ref if top_ref is not None else max(
        r["count"] for rows in measured.values() for r in rows)
    at = {n: next((r["point"] for r in measured[n] if r["count"] == pick),
                  None) for n in names}
    title = ctx.versus(f"Packet loss with {pick} sensor"
                       f"{'s' if pick != 1 else ''} tracked at once", at,
                       " %")
    cap_note = [f"{n} cannot track {r['count']}" for n in names
                for r in capped[n]]
    sub = ("Pooled over every window per receiver, Wilson 95 % intervals; "
           "rounds can differ in which receivers listened"
           + (f" · {'; '.join(cap_note)}" if cap_note else ""))
    svg = Svg(title)
    y = header(svg, title, sub)
    lane = 30 if any(capped.values()) else 0
    y = legend(svg, ctx, names, y + 4) + (4 if lane else 18)

    x0, x1 = PAD + 46, WIDTH - PAD
    plot_top = y + lane + (22 if lane else 0)
    plot_bot = plot_top + 260
    his = [r["hi"] for rows in measured.values() for r in rows]
    yt = nice_ticks(max(his))
    sy = linear(0, yt[-1], plot_bot, plot_top)
    band = (x1 - x0) / len(counts)
    cx = {c: x0 + band * (i + 0.5) for i, c in enumerate(counts)}
    dodge = {n: (i - (len(names) - 1) / 2) * 9 for i, n in enumerate(names)}

    y_axis(svg, sy, yt, x0, x1, "Packet loss, %")
    if lane:
        svg.line(x0, y + lane, x1, y + lane, GRID)
    for c in counts:
        svg.text(cx[c], plot_bot + 16, str(c), 11, INK2, "middle")
    svg.text((x0 + x1) / 2, plot_bot + 34, "Sensors tracked at once", 11,
             INK2, "middle")

    for n in names:
        color, rows = ctx.color(n), measured[n]
        pts = [(cx[r["count"]] + dodge[n], sy(r["point"])) for r in rows]
        if len(pts) > 1:
            svg.add(el("polyline",
                       points=" ".join(f"{a:.2f},{b:.2f}" for a, b in pts),
                       fill="none", stroke=color, stroke_width=2,
                       stroke_linejoin="round", stroke_linecap="round",
                       data_series=n,
                       data_counts=",".join(str(r["count"]) for r in rows)))
        for r, (px, py) in zip(rows, pts):
            svg.add(*whisker(sy(r["hi"]), sy(r["lo"]), px, color,
                             vertical=True))
            tip = (f"{n}, {r['count']} sensors: {r['point']:.3f} % loss "
                   f"(95 % {r['lo']:.3f}–{r['hi']:.3f} %), {r['missed']} of "
                   f"{r['sent']} missed, {r['windows']} window"
                   f"{'s' if r['windows'] != 1 else ''}")
            svg.add(marker(ctx.shape(n), px, py, color, r=4.5, title=tip,
                           data_series=n, data_count=r["count"],
                           data_value=repr(r["point"])))
        for r in capped[n]:
            px, py = cx[r["count"]] + dodge[n], y + lane / 2
            ch = r.get("channels")
            what = (f"not supported ({ch}-channel limit)" if ch
                    else "not supported (channel limit)")
            svg.add(el("g", "".join([
                el("circle", cx=px, cy=py, r=6, fill=SURFACE, stroke=color,
                   stroke_width=1.8),
                el("path", d=f"M{px - 3:.2f},{py - 3:.2f} l6,6 "
                             f"M{px + 3:.2f},{py - 3:.2f} l-6,6",
                   stroke=color, stroke_width=1.6, stroke_linecap="round")]),
                title=f"{n} at {r['count']} sensors: {what} - not measured, "
                      "not zero",
                data_series=n, data_count=r["count"], data_capacity="1",
                data_channels=ch))
            label = f"{n}: {what}"
            if px + 12 + tw(label, 11) <= WIDTH - PAD:
                svg.text(px + 12, py + 4, label, 11, INK)
            else:
                svg.text(px - 12, py + 4, label, 11, INK, "end")

    y = footer(svg, plot_bot + 36, ctx.footnote(
        "rounds pooled; each point's window count in its tooltip"))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# (b) scan
# ---------------------------------------------------------------------------

def chart_scan(ctx: Ctx, scan: dict | None) -> str:
    if not scan or not scan.get("metrics"):
        raise Skip("no scan metrics in the summary and no --scan-json given")
    metrics = scan["metrics"]
    names = ctx.sort(metrics)
    sim_mode = any((metrics[n].get("sim_devices_expected") or 0) > 0
                   for n in names if "error" not in metrics[n])

    def headline(m):
        return m.get("sim_sightings_per_s") if sim_mode else m.get(
            "sightings_per_s")

    vals = {n: headline(metrics[n]) for n in names
            if "error" not in metrics[n]}
    expected = max((metrics[n].get("sim_devices_expected") or 0
                    for n in names if "error" not in metrics[n]), default=0)
    what = (f"Sightings per second of the {expected} simulated sensor"
            f"{'s' if expected != 1 else ''}"
            if sim_mode else "Sightings per second, every device heard")
    title = ctx.versus(what, vals, "/s")
    bits = []
    if finite(scan.get("seconds")):
        bits.append(f"{scan['seconds']:.0f} s scan")
    if finite(scan.get("reopen")):
        bits.append(f"channel reopened every {num(scan['reopen'])} s")
    sub = (", ".join(bits) + " · " if bits else "") + (
        "headline counts the simulated sensors only; all-device rate in "
        "each tooltip" if sim_mode else
        "no simulated device numbers given: every device counts")
    svg = Svg(title)
    y = header(svg, title, sub)

    lw = label_width(names)
    x0, x1 = PAD + lw, WIDTH - PAD - 60
    svg.text(PAD, y + 4, "Sightings per second" + (
        " (simulated sensors)" if sim_mode else ""), 12, INK, weight=600)
    y += 22
    good = [v for v in vals.values() if finite(v)]
    xt = nice_ticks(max(good) if good else 1.0)
    sx = linear(0, xt[-1], x0, x1)
    row_h = 30
    top = y
    bottom = top + row_h * len(names)
    y = x_axis(svg, sx, xt, top, bottom, "Sightings per second")
    svg.line(x0, top, x0, bottom, AXIS)
    for i, n in enumerate(names):
        yc = top + row_h * (i + 0.5)
        svg.text(x0 - 12, yc + 4, n, 12, INK, "end")
        m = metrics[n]
        if "error" in m:
            svg.text(x0 + 4, yc + 4, f"error: {m['error']}", 11, INK2)
            continue
        v = vals[n]
        if not finite(v):
            svg.text(x0 + 4, yc + 4, "no sightings recorded", 11, INK2)
            continue
        tip = (f"{n}: {v:.3f} sightings/s"
               + (" from simulated sensors" if sim_mode else "")
               + f"; all devices {m.get('sightings_per_s') or 0:.3f}/s, "
               f"{m.get('sightings_total')} sightings in "
               f"{m.get('listening_s') or 0:.1f} s listening over "
               f"{m.get('opens')} opens")
        if sim_mode:
            tip += (f"; {m.get('sim_devices_heard')} of "
                    f"{m.get('sim_devices_expected')} simulated sensors "
                    f"heard, {m.get('sim_heard_every_open')} on every open")
        if sx(v) - x0 >= 0.5:
            svg.add(hbar(x0, sx(v), yc, 18, ctx.color(n), tip,
                         data_series=n, data_value=repr(v)))
        else:
            svg.add(el("line", x1=x0, y1=yc - 9, x2=x0, y2=yc + 9,
                       stroke=ctx.color(n), stroke_width=2, title=tip,
                       data_series=n, data_value=repr(v)))
        svg.text(sx(v) + 8, yc + 4, num(v), 12, INK)

    # Time to first sighting, one dot per simulated sensor per open.
    sims = {n: {k: d for k, d in (metrics[n].get("devices") or {}).items()
                if d.get("sim")} for n in names if "error" not in metrics[n]}
    if not sim_mode or not any(sims.values()):
        svg.text(PAD, y + 14, "Time to first sighting not drawn: no "
                 "simulated device numbers were given.", 11, INK2)
        y = footer(svg, y + 22, ctx.footnote())
        return svg.render(y, f"{title}. {sub}.")

    y += 22
    svg.text(PAD, y, "Time from channel open to first sighting, each "
             "simulated sensor on each open", 12, INK, weight=600)
    miss_w = 96
    x1b = WIDTH - PAD - miss_w
    lane0 = x1b + 30
    mx = (lane0 + WIDTH - PAD) / 2
    hits = [t for devs in sims.values() for d in devs.values()
            for t in (d.get("firsts") or []) if t is not None]
    xt2 = nice_ticks(max(hits) if hits else 1.0)
    sx2 = linear(0, xt2[-1], x0, x1b)
    row_h2 = 48
    top = y + 26
    bottom = top + row_h2 * len(names)
    svg.text(mx, top - 6, "missed", 11, INK2, "middle")
    y = x_axis(svg, sx2, xt2, top, bottom,
               "Seconds from open to first sighting (one dot per sensor per "
               "open; hollow ring = missed)")
    svg.line(x0, top, x0, bottom, AXIS)
    svg.line(lane0 - 6, top, lane0 - 6, bottom, AXIS)
    for i, n in enumerate(names):
        yc = top + row_h2 * (i + 0.5)
        svg.text(x0 - 12, yc, n, 12, INK, "end")
        devs = sims.get(n)
        if devs is None:
            svg.text(x0 + 4, yc + 4, f"error: {metrics[n].get('error')}",
                     11, INK2)
            continue
        color = ctx.color(n)
        every: list[float | None] = []
        misses = 0
        for j, (key, d) in enumerate(sorted(devs.items())):
            firsts = d.get("firsts")
            if firsts is None:
                continue
            dy = (j - (len(devs) - 1) / 2) * 3.6
            for k, t in enumerate(firsts):
                every.append(t)
                if t is None:
                    svg.add(el("circle",
                               cx=lane0 + 6 + (misses % 14) * 4.5,
                               cy=yc - 8 + (misses // 14 % 3) * 4.5, r=2.6,
                               fill=SURFACE, stroke=color, stroke_width=1.4,
                               title=f"{n} · {key} · open {k + 1}: missed",
                               data_series=n, data_value="miss"))
                    misses += 1
                else:
                    svg.add(el("circle", cx=sx2(t), cy=yc + dy, r=2.6,
                               fill=color, fill_opacity=0.45,
                               title=f"{n} · {key} · open {k + 1}: "
                                     f"{t:.3f} s",
                               data_series=n, data_value=repr(t)))
        med = ant_scan_rate.median_with_misses(every) if every else None
        if med is not None:
            svg.line(sx2(med), yc - 16, sx2(med), yc + 16, INK, 2,
                     data_series=n, data_median=repr(med))
        svg.text(x0 - 12, yc + 15,
                 f"median {med:.2f} s" if med is not None else
                 "median: miss", 11, INK2, "end",
                 title=f"{n}: median {med:.3f} s" if med is not None
                 else f"{n}: missed in half the opens or more")
        svg.text(mx, yc + (14 if misses else 4), f"{misses} of {len(every)}",
                 11, INK if misses else INK2, "middle")
    y = footer(svg, y, ctx.footnote(
        f"scan round {scan['round']}" if scan.get("round") else
        "median counts a miss as slower than any sighting"))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# (c) USB latency
# ---------------------------------------------------------------------------

def chart_usb_latency(ctx: Ctx) -> str:
    metrics = ((ctx.summary.get("usb") or {}).get("metrics")) or {}
    if not metrics:
        raise Skip("no usb metrics in the summary")
    names = ctx.sort(metrics)
    p50 = {n: metrics[n].get("p50") for n in names}
    title = ctx.versus("USB round trip, median", p50, " ms")
    sub = "Median (p50, filled) and 99th percentile (p99, hollow) per USB " \
          "receiver; p90, max, mean and timeouts in the tooltips"
    svg = Svg(title)
    y = header(svg, title, sub) + 4
    lw = label_width(names)
    x0, x1 = PAD + lw, WIDTH - PAD - 150
    vals = [v for n in names for v in (metrics[n].get("p50"),
                                       metrics[n].get("p99")) if finite(v)]
    if not vals:
        raise Skip("usb metrics carry no p50/p99 figures")
    xt = nice_ticks(max(vals))
    sx = linear(0, xt[-1], x0, x1)
    row_h = 34
    top = y
    bottom = top + row_h * len(names)
    y = x_axis(svg, sx, xt, top, bottom, "Round trip, ms")
    svg.line(x0, top, x0, bottom, AXIS)
    for i, n in enumerate(names):
        m, yc, color = metrics[n], top + row_h * (i + 0.5), ctx.color(n)
        svg.text(x0 - 12, yc + 4, n, 12, INK, "end")
        a, b = m.get("p50"), m.get("p99")
        if not (finite(a) and finite(b)):
            svg.text(x0 + 4, yc + 4, f"no figures (rc {m.get('rc')})", 11,
                     INK2)
            continue
        extra = ", ".join(
            [f"{k} {m[k]:.3f} ms" for k in ("p90", "max", "mean")
             if finite(m.get(k))]
            + [f"{m.get('timeouts')} timeouts"]
            + ([f"{m['msgs_per_s']:.0f} msgs/s"]
               if finite(m.get("msgs_per_s")) else []))
        svg.line(sx(a), yc, sx(b), yc, color, 2)
        svg.add(marker("circle", sx(b), yc, color, 5, hollow=True,
                       title=f"{n} p99: {b:.3f} ms; {extra}",
                       data_series=n, data_stat="p99", data_value=repr(b)))
        svg.add(marker("circle", sx(a), yc, color, 5,
                       title=f"{n} p50: {a:.3f} ms; {extra}",
                       data_series=n, data_stat="p50", data_value=repr(a)))
        svg.text(x1 + 18, yc + 4, f"p50 {a:.2f} · p99 {b:.2f} ms", 12, INK)
    y = footer(svg, y, ctx.footnote("USB receivers only"))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# Per-round row panels: (d) acked, (e) acquire
# ---------------------------------------------------------------------------

def _round_panels(ctx: Ctx, metric: str) -> list[tuple[dict, dict]]:
    return [(r, r["metrics"][metric]) for r in ctx.summary.get("rounds") or []
            if (r.get("metrics") or {}).get(metric)]


def chart_acked(ctx: Ctx) -> str:
    panels = _round_panels(ctx, "acked")
    if not panels:
        raise Skip("no round has acked metrics")
    rates: dict[str, dict[str, tuple]] = {}
    for rnd, data in panels:
        for n, a in data.items():
            sent, done = a.get("sent") or 0, a.get("completed")
            if sent and done is not None:
                rates.setdefault(rnd["round"], {})[n] = ant_compare.wilson(
                    sent - done, sent)
    allv = [w for d in rates.values() for w in d.values()]
    if not allv:
        raise Skip("acked metrics have no sent/completed counts")
    ref = ctx.reference
    title = "Acked transfers that failed"
    refv = [d[ref][0] for d in rates.values() if ref in d]
    brd = [w[0] for d in rates.values() for n, w in d.items()
           if ctx.is_board(n)]
    bits = [f"{ref} {span(refv, ' %')}" if refv else None,
            f"RadiANT {span(brd, ' %')}" if brd else None]
    if any(bits):
        title += ": " + ", ".join(b for b in bits if b)
    title += " across rounds" if len(panels) > 1 else ""
    sub = "Failed = sent minus completed, Wilson 95 % intervals"
    names_all = ctx.sort({n for _, d in panels for n in d})
    svg = Svg(title)
    y = header(svg, title, sub)
    lw = label_width(names_all)
    x0, x1 = PAD + lw, WIDTH - PAD - 70
    xt = nice_ticks(max(w[2] for w in allv))
    sx = linear(0, xt[-1], x0, x1)
    row_h = 28
    for rnd, data in panels:
        svg.text(PAD, y + 6, round_label(rnd), 12, INK, weight=600)
        top = y + 16
        names = ctx.sort(data)
        bottom = top + row_h * len(names)
        for t in xt:
            svg.line(sx(t), top, sx(t), bottom, GRID)
        svg.line(x0, top, x0, bottom, AXIS)
        for i, n in enumerate(names):
            yc, a, color = top + row_h * (i + 0.5), data[n], ctx.color(n)
            svg.text(x0 - 12, yc + 4, n, 12, INK, "end")
            w = rates.get(rnd["round"], {}).get(n)
            if w is None:
                svg.text(x0 + 4, yc + 4, "no sent count", 11, INK2)
                continue
            p, lo, hi = w
            fails = a["sent"] - a["completed"]
            svg.add(*whisker(sx(lo), sx(hi), yc, color))
            svg.add(marker(ctx.shape(n), sx(p), yc, color, 4.5,
                           title=f"Round {rnd['round']}, {n}: {p:.3f} % "
                                 f"failed (95 % {lo:.3f}–{hi:.3f} %), "
                                 f"{fails} of {a['sent']} not completed; "
                                 f"peer received {a.get('peer_received')}, "
                                 f"{a.get('blocks')} blocks, "
                                 f"{a.get('errors')} errors",
                           data_series=n, data_round=rnd["round"],
                           data_value=repr(p)))
            svg.text(x1 + 14, yc + 4, f"{num(p)} %", 12, INK)
        y = bottom + 14
    y = x_axis(svg, sx, xt, y - 14, y - 14, "Failed acked transfers, %")
    y = footer(svg, y, ctx.footnote("blocks per receiver in the tooltips"))
    return svg.render(y, f"{title}. {sub}.")


def chart_acquire(ctx: Ctx) -> str:
    panels = _round_panels(ctx, "acquire")
    if not panels:
        raise Skip("no round has acquire metrics")
    ref = ctx.reference
    refv = [d[ref].get("median") for _, d in panels if ref in d]
    brd = [a.get("median") for _, d in panels for n, a in d.items()
           if ctx.is_board(n)]
    title = "Median time to acquire a sensor"

    def told(values):
        """Finite medians as a span; a missed median is said, not hidden."""
        missed = sum(1 for v in values if not finite(v))
        txt = span(values, " s")
        if missed:
            txt = (f"{txt} (miss in {missed} round{'s' if missed > 1 else ''})"
                   if txt else "miss")
        return txt

    bits = [f"{ref} {told(refv)}" if refv else None,
            f"RadiANT {told(brd)}" if brd else None]
    if any(bits):
        title += ": " + ", ".join(b for b in bits if b)
    title += " across rounds" if len(panels) > 1 else ""
    sub = ("Dot: median; bar: interquartile range; a miss counts as slower "
           "than any acquisition and is labelled \"miss\", never a number")
    names_all = ctx.sort({n for _, d in panels for n in d})
    svg = Svg(title)
    y = header(svg, title, sub)
    lw = label_width(names_all)
    x0, x1 = PAD + lw, WIDTH - PAD - 110
    vals = [a.get(k) for _, d in panels for a in d.values()
            for k in ("median", "q1", "q3") if finite(a.get(k))]
    xt = nice_ticks(max(vals) if vals else 1.0)
    sx = linear(0, xt[-1], x0, x1)
    row_h = 28

    def sfmt(v):
        return f"{v:.3f} s" if finite(v) else "miss"

    for rnd, data in panels:
        svg.text(PAD, y + 6, round_label(rnd), 12, INK, weight=600)
        top = y + 16
        names = ctx.sort(data)
        bottom = top + row_h * len(names)
        for t in xt:
            svg.line(sx(t), top, sx(t), bottom, GRID)
        svg.line(x0, top, x0, bottom, AXIS)
        for i, n in enumerate(names):
            yc, a, color = top + row_h * (i + 0.5), data[n], ctx.color(n)
            svg.text(x0 - 12, yc + 4, n, 12, INK, "end")
            med, q1, q3 = a.get("median"), a.get("q1"), a.get("q3")
            tip = (f"Round {rnd['round']}, {n}: median {sfmt(med)}, IQR "
                   f"{sfmt(q1)}–{sfmt(q3)}; {a.get('acquired')} of "
                   f"{a.get('n')} acquired, {a.get('misses')} missed")
            if finite(q1):
                end = sx(q3) if finite(q3) else x1
                # Tall and dense enough to read on its own: at 8 px and
                # 35 % the lighter series' bars all but vanished on white.
                svg.add(el("rect", x=sx(q1), y=yc - 5,
                           width=max(1.0, end - sx(q1)), height=10, rx=5,
                           fill=color, fill_opacity=0.6, title=tip,
                           data_series=n, data_iqr="1"))
                if not finite(q3):
                    svg.add(el("path", d=f"M{x1:.2f},{yc - 6:.2f} "
                                         f"l7,6 l-7,6 Z", fill=color,
                               title="upper quartile is a miss"))
            misses = a.get("misses") or 0
            label = f"{num(med)} s" if finite(med) else "miss"
            if misses:
                label += f" · {misses} missed"
            if finite(med):
                svg.add(marker(ctx.shape(n), sx(med), yc, color, 4.5,
                               title=tip, data_series=n,
                               data_round=rnd["round"],
                               data_value=repr(med)))
                svg.text(x1 + 14, yc + 4, label, 12, INK)
            else:
                # No median to place: the label is the data mark.
                svg.text(x1 + 14, yc + 4, label, 12, INK, title=tip,
                         data_series=n, data_round=rnd["round"],
                         data_value="miss")
        y = bottom + 14
    y = x_axis(svg, sx, xt, y - 14, y - 14, "Time to acquire, s")
    n_tries = sorted({a.get("n") for _, d in panels for a in d.values()})
    y = footer(svg, y, ctx.footnote(
        f"{'/'.join(str(v) for v in n_tries)} attempts per receiver per "
        "round" if n_tries and None not in n_tries else ""))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# (f) sensitivity ladder
# ---------------------------------------------------------------------------

def chart_sensitivity(ctx: Ctx) -> str:
    panels = [(r, d) for r, d in _round_panels(ctx, "ladder")
              if any((v or {}).get("steps") for v in d.values())]
    if not panels:
        raise Skip("no round has ladder steps")
    rounds = ", ".join(str(r["round"]) for r, _ in panels)
    title = f"Packet loss against transmitter power, ladder round" \
            f"{'s' if len(panels) > 1 else ''} {rounds}"
    sub = ("Each rung as recorded; a rung without a loss figure is left "
           "blank. Knee and the ladder's own trust note in each line's "
           "tooltip")
    names_all = ctx.sort({n for _, d in panels for n in d})
    svg = Svg(title)
    y = header(svg, title, sub)
    y = legend(svg, ctx, names_all, y + 4) + 16
    steps = [s for _, d in panels for v in d.values()
             for s in (v or {}).get("steps") or []]
    dbm = [s["tx_power_dbm"] for s in steps if finite(s.get("tx_power_dbm"))]
    loss = [s["loss_pct"] for s in steps if finite(s.get("loss_pct"))]
    xt = nice_ticks(max(dbm), min(dbm), 6)
    yt = nice_ticks(max(loss) if loss else 1.0)
    cols = 1 if len(panels) == 1 else 2
    gap = 56
    pw = (WIDTH - 2 * PAD - 44 - (cols - 1) * gap) / cols
    ph = 210
    for i, (rnd, data) in enumerate(panels):
        col, row = i % cols, i // cols
        x0 = PAD + 44 + col * (pw + gap)
        x1 = x0 + pw
        top = y + row * (ph + 96) + 40
        svg.text(x0 - 44, top - 34, round_label(rnd), 12, INK, weight=600)
        sx = linear(xt[0], xt[-1], x0, x1)
        sy = linear(0, yt[-1], top + ph, top)
        y_axis(svg, sy, yt, x0, x1, "Loss, %" if col == 0 else "")
        for t in xt:
            svg.text(sx(t), top + ph + 15, tick_fmt(t), 11, INK2, "middle")
        svg.text((x0 + x1) / 2, top + ph + 32, "Transmitter power, dBm", 11,
                 INK2, "middle")
        for n in ctx.sort(data):
            v, color = data[n] or {}, ctx.color(n)
            pts = sorted(((s["tx_power_dbm"], s.get("loss_pct"), s)
                          for s in v.get("steps") or []
                          if finite(s.get("tx_power_dbm"))),
                         key=lambda t: t[0])
            note = (f"{n}, round {rnd['round']}: knee "
                    + (f"{v['knee_dbm']:.1f} dBm" if finite(v.get("knee_dbm"))
                       else "none")
                    + ("" if v.get("dial_trustworthy") else
                       "; dial not trustworthy")
                    + (f"; {v['reason']}" if v.get("reason") else ""))
            run: list[str] = []
            for d, lp, _ in pts + [(None, None, None)]:
                if finite(lp):
                    run.append(f"{sx(d):.2f},{sy(lp):.2f}")
                    continue
                if len(run) > 1:
                    svg.add(el("polyline", points=" ".join(run), fill="none",
                               stroke=color, stroke_width=2,
                               stroke_linejoin="round", title=note,
                               data_series=n))
                run = []
            for d, lp, s in pts:
                if finite(lp):
                    svg.add(marker(ctx.shape(n), sx(d), sy(lp), color, 3.2,
                                   title=f"{n}, round {rnd['round']}, "
                                         f"{d} dBm: {lp:.3f} % loss "
                                         f"({s.get('loss_basis')})",
                                   data_series=n, data_round=rnd["round"],
                                   data_dbm=d, data_value=repr(lp)))
    rows = (len(panels) + cols - 1) // cols
    y = footer(svg, y + rows * (ph + 96) - 18, ctx.footnote(
        "the chart draws the ladder as recorded and does not judge it"))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# (g) capacity tiles
# ---------------------------------------------------------------------------

def chart_capacity(ctx: Ctx) -> str:
    ident = ctx.summary.get("identity") or {}
    names = [n for n in ctx.sort(ident)
             if isinstance(ident[n], dict) and ("channels" in ident[n]
                                                or "networks" in ident[n])]
    if not names:
        raise Skip("identity has no channel or network counts")

    def pair(n):
        c, k = ident[n].get("channels"), ident[n].get("networks")
        return (f"{c if c is not None else 'unreported'} channels, "
                f"{k if k is not None else 'unreported'} networks")

    ref = ctx.reference
    boards = {pair(n) for n in names if ctx.is_board(n)}
    bits = []
    if len(boards) == 1:
        bits.append(f"RadiANT receivers: {boards.pop()}")
    if ref in names:
        bits.append(f"{ref}: {pair(ref)}")
    title = (" · ".join(bits) if bits else "Channels and networks per "
             "receiver")
    sub = "As each receiver reports in its capabilities reply"
    svg = Svg(title)
    y = header(svg, title, sub) + 4
    per_row = min(5, len(names))
    gap = 12
    w = (WIDTH - 2 * PAD - gap * (per_row - 1)) / per_row
    h = 132
    for i, n in enumerate(names):
        col, row = i % per_row, i // per_row
        x, ty = PAD + col * (w + gap), y + row * (h + gap)
        d = ident[n]
        svg.add(el("rect", x=x, y=ty, width=w, height=h, rx=8,
                   fill="#f9f9f9", stroke="rgba(11,11,11,0.10)"))
        svg.add(el("rect", x=x + 12, y=ty + 12, width=24, height=4, rx=2,
                   fill=ctx.color(n)))
        svg.text(x + 12, ty + 34, n, 13, INK, weight=600)
        for field, yy in (("channels", 72), ("networks", 108)):
            v = d.get(field)
            if v is None:
                body = el("tspan", escape(f"{field} not reported"),
                          font_size=12, fill=INK2)
            else:
                body = (el("tspan", escape(str(v)), font_size=28,
                           font_weight=600, fill=INK)
                        + el("tspan", escape(field), dx=6, font_size=12,
                             fill=INK2))
            svg.add(el("text", body, x=x + 12, y=ty + yy,
                       title=f"{n}: {v} {field}" if v is not None
                       else f"{n}: {field} not reported",
                       data_series=n, data_field=field,
                       data_value="" if v is None else str(v)))
        if d.get("version"):
            svg.text(x + 12, ty + h - 8, str(d["version"]), 10, INK2)
    rows = (len(names) + per_row - 1) // per_row
    y = footer(svg, y + rows * (h + gap) + 2, ctx.footnote(
        "capabilities reply read in the identity phase", measured=False))
    return svg.render(y, f"{title}. {sub}.")


# ---------------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------------

def scan_source(summary: dict, rig, scan_json: Path | None,
                sim_numbers: list[int] | None) -> dict | None:
    """{metrics, seconds, reopen, round}: the summary's own scan block
    first, then a round's scan metrics, then --scan-json."""
    top = summary.get("scan")
    if top and top.get("metrics"):
        return top
    for rnd in summary.get("rounds") or []:
        m = (rnd.get("metrics") or {}).get("scan")
        if m:
            return {"metrics": m, "round": rnd.get("round")}
    if not scan_json:
        return None
    doc = json.loads(Path(scan_json).read_text(encoding="utf-8"))
    names: dict[str, str] = {}
    if rig is not None:
        names.update({d.target.value: d.name for d in rig.devices.values()})
    for n, d in (summary.get("devices") or {}).items():
        for key in ("usb", "address"):
            v = (d or {}).get(key)
            if isinstance(v, str) and v:
                names[v.split(":", 1)[-1]] = n
    sims = sim_numbers if sim_numbers is not None else (
        (top or {}).get("sim_numbers"))
    return {"metrics": ant_compare.scan_metrics(doc, names, sims),
            "seconds": doc.get("seconds"), "reopen": doc.get("reopen")}


def render_all(summary: dict, out: Path, rig=None,
               scan_json: Path | None = None,
               sim_numbers: list[int] | None = None,
               commit: str | None = None, date: str | None = None
               ) -> list[str]:
    """Write every chart that has data; return the printed lines."""
    ctx = Ctx(summary, rig, commit, date)
    charts = [
        ("loss_vs_count", lambda: chart_loss_vs_count(ctx)),
        ("scan", lambda: chart_scan(ctx, scan_source(summary, rig, scan_json,
                                                     sim_numbers))),
        ("usb_latency", lambda: chart_usb_latency(ctx)),
        ("acked", lambda: chart_acked(ctx)),
        ("acquire", lambda: chart_acquire(ctx)),
        ("sensitivity", lambda: chart_sensitivity(ctx)),
        ("capacity", lambda: chart_capacity(ctx)),
    ]
    lines = []
    for name, build in charts:
        try:
            text = build()
        except Skip as why:
            lines.append(f"skipped {name}: {why}")
            continue
        out.mkdir(parents=True, exist_ok=True)
        path = out / f"{name}.svg"
        path.write_text(text, encoding="utf-8")
        lines.append(str(path))
    return lines


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("summary", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--rig", type=Path)
    ap.add_argument("--scan-json", type=Path)
    ap.add_argument("--scan-sim-numbers")
    ap.add_argument("--commit")
    ap.add_argument("--date")
    args = ap.parse_args(argv)
    summary = json.loads(args.summary.read_text(encoding="utf-8"))
    rig = ant_compare.load_rig(args.rig) if args.rig else None
    sims = ([int(v) for v in args.scan_sim_numbers.split(",") if v.strip()]
            if args.scan_sim_numbers else None)
    out = args.out or args.summary.parent / "charts"
    for line in render_all(summary, out, rig, args.scan_json, sims,
                           args.commit, args.date):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
