"""Share of time the NETPIE Feed is missing, before and after a split time (e.g. a gateway flash).

A gap is a step between two washer-2 points longer than --gap seconds (points normally come
every 2 s). Without --split, the split is the gateway boot time from the shadow `diag.up_s`.

  uv run python tools/feed_gaps.py [--hours 48] [--split "2026-11-23 18:30"] [--gap 120]

Credentials: same as export_feed.py (NETPIE_CLIENT_ID / NETPIE_TOKEN).
"""
import argparse
import datetime as dt
import json
import os
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(__file__))
import export_feed as ef  # noqa: E402

BKK = dt.timezone(dt.timedelta(hours=7))


def fmt(ms):
    return dt.datetime.fromtimestamp(ms / 1000, BKK).strftime("%m-%d %H:%M")


def shadow(cid, tok):
    req = urllib.request.Request("https://api.netpie.io/v2/device/shadow/data",
                                 headers={"Authorization": f"Device {cid}:{tok}"})
    return json.load(urllib.request.urlopen(req, timeout=20))


def lost(ts, start, end, gap_s):
    """(seconds lost, gap count) within [start, end], counting a trailing gap up to `end`."""
    t = [x for x in ts if start <= x <= end]
    if not t:
        return (end - start) / 1000, 1
    edges = [start] + t + [end]
    gaps = [(b - a) / 1000 for a, b in zip(edges, edges[1:])]
    big = [g for g in gaps if g > gap_s]
    return sum(big), len(big)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hours", type=float, default=48)
    ap.add_argument("--split", help='"YYYY-MM-DD HH:MM" Bangkok time; default = gateway boot')
    ap.add_argument("--gap", type=float, default=120)
    a = ap.parse_args()

    cid, tok = ef.credentials(os.environ)
    now = int(time.time() * 1000)
    start = now - int(a.hours * 3600 * 1000)
    points, failed = ef.fetch(cid, tok, start, now)
    if failed:
        print(f"warning: {len(failed)} Feed chunk(s) failed, gaps there are fetch errors")
    rows = ef.to_rows(points)
    ts = sorted({int(r["ts_ms"]) for r in rows if str(r["washer"]) == "2"})

    s = shadow(cid, tok)
    diag = s.get("data", {}).get("diag")
    print(f"now {fmt(now)}, shadow modified {fmt(s.get('modified', 0))}, diag {diag}")
    if a.split:
        split = int(dt.datetime.strptime(a.split, "%Y-%m-%d %H:%M").replace(tzinfo=BKK).timestamp() * 1000)
    elif diag and "up_s" in diag:
        split = s["modified"] - diag["up_s"] * 1000
        print(f"split = gateway boot {fmt(split)} (from diag.up_s; wrong if it rebooted since the flash)")
    else:
        sys.exit("no diag in the shadow (new firmware not running?); pass --split")

    for label, a0, a1 in (("before", start, split), ("after", split, now)):
        if a1 <= a0:
            continue
        sec, n = lost(ts, a0, a1, a.gap)
        span = (a1 - a0) / 1000
        print(f"{label:6s} {fmt(a0)} -> {fmt(a1)}  ({span / 3600:4.1f} h): "
              f"{n:3d} gaps > {a.gap:.0f} s, {sec / 60:6.1f} min lost = {100 * sec / span:5.1f}%")


if __name__ == "__main__":
    main()
