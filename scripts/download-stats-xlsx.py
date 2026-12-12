"""Build downloads.xlsx from the daily snapshots that download-stats.ps1 appends to downloads.csv.

A Summary front page (totals table, and one chart with a coloured line per product) plus one tab per product holding
that product's data (with its own chart). Each chart is tagged with the GitHub release dates that fall inside the
recorded range, as dashed vertical lines named by release tag.
Usage: python download-stats-xlsx.py <stats-folder> [owner/repo]
"""
import csv
import datetime as dt
import json
import math
import subprocess
import sys
from pathlib import Path

from openpyxl import Workbook
from openpyxl.chart import ScatterChart, Reference, Series
from openpyxl.chart.label import DataLabel, DataLabelList
from openpyxl.chart.shapes import GraphicalProperties
from openpyxl.styles import Alignment, Font, PatternFill
from openpyxl.utils import get_column_letter

out_dir = Path(sys.argv[1])
repo = sys.argv[2] if len(sys.argv) > 2 else "AndyTuke/mu-family"
csv_path = out_dir / "downloads.csv"
xlsx_path = out_dir / "downloads.xlsx"

# Phase 1: snapshots -> {app: {date: downloads}}, keeping the LAST row of each day (a day can have several runs).
history = {}
with open(csv_path, newline="", encoding="utf-8-sig") as f:
    for row in csv.DictReader(f):
        day = dt.date.fromisoformat(row["date"])
        history.setdefault(row["product"], {})[day] = int(row["downloads"])
if not history:
    sys.exit("downloads.csv has no rows")
all_days = sorted({d for series in history.values() for d in series})
first_day, last_day = all_days[0], all_days[-1]

# Phase 2: release dates (family releases ship every app at once, so one list serves every chart).
raw = subprocess.run(["gh", "api", "--paginate", f"repos/{repo}/releases", "--jq",
                      ".[] | [.tag_name, .published_at] | @tsv"], capture_output=True, text=True, check=True).stdout
releases = []
for line in raw.splitlines():
    tag, published = line.split("\t")
    releases.append((tag, dt.date.fromisoformat(published[:10])))
releases.sort(key=lambda r: r[1])
in_range = [(t, d) for t, d in releases if first_day <= d <= last_day]

# Phase 3: workbook.
wb = Workbook()
head_fill = PatternFill("solid", fgColor="2B2B2B")
head_font = Font(bold=True, color="FFFFFF")
palette = ["4E79A7", "F28E2B", "59A14F", "E15759", "76B7B2", "EDC948", "B07AA1", "FF9DA7", "9C755F", "BAB0AC"]


def style_header(ws, ncols):
    for c in range(1, ncols + 1):
        cell = ws.cell(row=1, column=c)
        cell.fill, cell.font = head_fill, head_font
        cell.alignment = Alignment(horizontal="center")
        ws.column_dimensions[get_column_letter(c)].width = 14


def add_release_lines(ws, chart, top, first_free_row, col):
    """Dashed vertical line per in-range release, drawn from a 2-point helper table placed out of the way."""
    # Headroom above the marker so its label sits under the chart title: the axis top is a round number past it.
    step = max(1, 10 ** int(math.log10(max(top, 1))) // 2)
    chart.y_axis.scaling.min = 0
    chart.y_axis.scaling.max = math.ceil(top * 1.15 / step) * step
    r = first_free_row
    for tag, day in in_range:
        ws.cell(row=r, column=col, value=day).number_format = "yyyy-mm-dd"
        ws.cell(row=r, column=col + 1, value=0)
        ws.cell(row=r + 1, column=col, value=day).number_format = "yyyy-mm-dd"
        ws.cell(row=r + 1, column=col + 1, value=top)
        ws.cell(row=r, column=col + 2, value=tag)
        xs = Reference(ws, min_col=col, min_row=r, max_row=r + 1)
        ys = Reference(ws, min_col=col + 1, min_row=r, max_row=r + 1)
        s = Series(ys, xs, title=f"Release {tag}")
        s.marker.symbol = "none"
        s.graphicalProperties = GraphicalProperties()
        s.graphicalProperties.line.solidFill = "888888"
        s.graphicalProperties.line.dashStyle = "dash"
        s.graphicalProperties.line.width = 12700
        label = DataLabel(idx=1, showSerName=True, showVal=False, showCatName=False, showLegendKey=False, dLblPos="t")
        s.dLbls = DataLabelList(dLbl=[label], showVal=False, showSerName=False, showCatName=False, showLegendKey=False)
        chart.series.append(s)
        r += 3


def new_chart(title, width, height):
    ch = ScatterChart()
    ch.title, ch.style, ch.width, ch.height = title, 2, width, height
    ch.x_axis.number_format, ch.x_axis.majorTimeUnit = "d mmm", "days"
    ch.x_axis.delete = ch.y_axis.delete = False
    ch.x_axis.tickLblPos = "low"
    ch.x_axis.majorGridlines = None   # horizontal gridlines only: the date lines would crowd the release markers
    ch.y_axis.majorGridlines.spPr = GraphicalProperties()
    ch.y_axis.majorGridlines.spPr.line.solidFill = "D9D9D9"
    ch.legend.position = "b"
    ch.legend.overlay = False       # the legend gets its own strip, never drawn over the axis
    ch.visible_cells_only = False   # the release markers' helper cells are hidden columns
    return ch


def line_series(ws, ref_x, ref_y, name, colour):
    s = Series(ref_y, ref_x, title=name)
    s.marker.symbol = "circle"
    s.marker.size = 6
    s.graphicalProperties = GraphicalProperties()
    s.graphicalProperties.line.solidFill = colour
    s.graphicalProperties.line.width = 22000
    s.marker.graphicalProperties = GraphicalProperties(solidFill=colour)
    s.marker.graphicalProperties.line.solidFill = colour
    s.smooth = False
    return s


apps = sorted(history, key=lambda a: -history[a][last_day] if last_day in history[a] else 0)
colour_of = {a: palette[i % len(palette)] for i, a in enumerate(apps)}

# Each app's daily totals over the whole range: a missing snapshot repeats the last known total.
series = {}
for a in apps:
    run, vals = 0, []
    for day in all_days:
        run = history[a].get(day, run)
        vals.append(run)
    series[a] = vals

# Phase 4: the Summary front page - a totals table and one chart with a coloured line per app. The chart's lines read the
# product tabs' data (every tab has the same dates in the same rows), so the numbers live in one place.
sm = wb.active
sm.title = "Summary"
sm["A1"] = "mu downloads"
sm["A1"].font = Font(bold=True, size=16)
sm["A2"] = f"Windows zips, all versions. {first_day:%d %b %Y} to {last_day:%d %b %Y}; updated {dt.datetime.now():%d %b %Y %H:%M}."
sm["A2"].font = Font(italic=True, color="666666")
week_ago = last_day - dt.timedelta(days=7)
week_idx = max([i for i, d in enumerate(all_days) if d <= week_ago], default=0)
header_row = 4
for c, h in enumerate(["Product", "Total", "Since last run", "Last 7 days"], start=1):
    cell = sm.cell(row=header_row, column=c, value=h)
    cell.fill, cell.font = head_fill, head_font
    cell.alignment = Alignment(horizontal="center")
sm.column_dimensions["A"].width = 16
for col in "BCD":
    sm.column_dimensions[col].width = 14
r = header_row
for a in apps:
    r += 1
    v = series[a]
    sm.cell(row=r, column=1, value=a).font = Font(bold=True, color=colour_of[a])
    sm.cell(row=r, column=2, value=v[-1])
    sm.cell(row=r, column=3, value=v[-1] - v[-2] if len(v) > 1 else None)
    sm.cell(row=r, column=4, value=v[-1] - v[week_idx])
r += 1
sm.cell(row=r, column=1, value="All").font = Font(bold=True)
for c in (2, 3, 4):
    col = get_column_letter(c)
    sm.cell(row=r, column=c, value=f"=SUM({col}{header_row + 1}:{col}{r - 1})").font = Font(bold=True)
sm.cell(row=r + 2, column=1, value="Counts include repeat downloads, bots and scanners, and fall if a release file is deleted "
                                     "or re-uploaded. Dashed lines mark releases.").font = Font(italic=True, color="666666")

n = len(all_days) + 1   # last data row on each product tab
chart = new_chart("Downloads per product (cumulative)", 26, 14)
for a in apps:
    ws_name = f"'{a}'"
    xs = Reference(range_string=f"{ws_name}!$A$2:$A${n}")
    ys = Reference(range_string=f"{ws_name}!$B$2:$B${n}")
    chart.series.append(line_series(None, xs, ys, a, colour_of[a]))
# The release markers' helper cells sit far right on the Summary, out of sight.
helper_col = 30
add_release_lines(sm, chart, int(max(v[-1] for v in series.values()) * 1.1) + 1, 2, helper_col)
for c in range(helper_col, helper_col + 3):
    sm.column_dimensions[get_column_letter(c)].hidden = True
sm.add_chart(chart, "F4")

# Phase 5: one tab per product - Date, Total, Change since the previous day, Release published that day - with its chart beside.
release_on = {}
for tag, day in releases:
    release_on.setdefault(day, []).append(tag)
for a in apps:
    ws = wb.create_sheet(a)
    ws.sheet_properties.tabColor = colour_of[a]
    ws.append(["Date", "Total downloads", "Change", "Release"])
    style_header(ws, 4)
    ws.column_dimensions["D"].width = 22
    prev = None
    for day, run in zip(all_days, series[a]):
        ws.append([day, run, (run - prev) if prev is not None else None, ", ".join(release_on.get(day, []))])
        ws.cell(row=ws.max_row, column=1).number_format = "yyyy-mm-dd"
        prev = run
    ws.freeze_panes = "A2"
    ch = new_chart(f"{a} downloads (cumulative)", 20, 10)
    ch.series.append(line_series(ws, Reference(ws, min_col=1, min_row=2, max_row=n),
                                 Reference(ws, min_col=2, min_row=2, max_row=n), a, colour_of[a]))
    add_release_lines(ws, ch, int(max(series[a][-1], 1) * 1.1) + 1, 2, 30)
    for c in range(30, 33):
        ws.column_dimensions[get_column_letter(c)].hidden = True
    ch.legend = None
    ws.add_chart(ch, "F2")

try:
    wb.save(xlsx_path)
except PermissionError:
    sys.exit(f"{xlsx_path} is open in Excel: close it and run again (the CSV history is safe)")
print(f"wrote {xlsx_path} ({len(apps)} apps, {len(all_days)} days, {len(in_range)} releases on the chart)")
