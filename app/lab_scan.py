"""Matched-frequency, paired RX bench comparisons, not a spectrum scan."""

from collections import defaultdict
from statistics import mean, median

from lab_trace import continuous


def _samples(trace, noise):
    # Use the nominal physical centre, never a hop position or group ID.
    samples = defaultdict(list)
    for e in trace.events:
        if e.kind > 4 or e.channel == 255:
            continue
        # Keep the centre in the coverage denominator even if no RSSI was read.
        values = samples[trace.frequency(e)]
        if not noise or e.noise != -128:
            values.append(e.noise if noise else int(e.kind == 0) * 100)
    return samples


def _metric(traces, eligible, noise):
    samples = [_samples(trace, noise) for trace in traces]
    union = set().union(*samples)
    totals = [sum(map(len, run.values())) for run in samples]
    common = sorted(freq for freq in union if all(len(run.get(freq, ())) >= 2 for run in samples))
    counts = [sum(len(run[freq]) for freq in common) for run in samples]
    warnings = []
    if len(common) < 4 or min(counts) < 12:
        warnings.append("small")
    # Unknown channels and missing RSSI must not make coverage look better.
    if len(common) * 2 < len(union) or any(c * 2 < n for c, n in zip(counts, eligible)):
        warnings.append("coverage")
    if max(counts) > min(counts) * 2:
        warnings.append("imbalance")
    rows = []
    # Each frequency and run has equal weight even if a channel repeats
    # disproportionately often (e.g., the synchronisation channel).
    statistic = median if noise else mean
    for freq in common:
        values = [statistic(run[freq]) for run in samples]
        row = dict(hz=freq, n=[len(run[freq]) for run in samples],
                   values=values, aa=values[-1] - values[0])
        if len(traces) == 4:
            a1, b1, b2, a2 = values
            row.update(ba=(b1 - a1 + b2 - a2) / 2, bb=b2 - b1)
        rows.append(row)
    result = dict(observed=len(union), totals=totals, matched=counts, rows=rows, warnings=warnings)
    if rows:
        # Compare the within-condition discrepancies per frequency before
        # averaging: positive and negative drift must not cancel each other.
        def average(key, absolute=False):
            return mean(abs(row[key]) if absolute else row[key] for row in rows)

        summary = dict(aa=average("aa"), aa_spread=average("aa", True))
        if len(traces) == 4:
            summary.update(ba=average("ba"), bb_spread=average("bb", True))
        # Practical repeatability guards, not significance tests.
        if max(summary["aa_spread"], summary.get("bb_spread", 0)) > (3 if noise else 10):
            warnings.append("scatter")
        # Only the displayed values may be rounded, never inputs to the guard.
        result.update((key, round(value, 2)) for key, value in summary.items())
        for row in rows:
            row["values"] = [round(x, 2) for x in row["values"]]
            for key in ("aa", "ba", "bb"):
                if key in row:
                    row[key] = round(row[key], 2)
    return result


def scan(traces):
    if len(traces) not in (2, 4) or any(t.role != "RX" for t in traces):
        raise ValueError("SELF-SCAN: нужны два (A/A) или четыре (A/B/B/A) журнала RX по порядку.")
    warnings = []
    if len({(t.first_hz, t.step_hz, t.channels) for t in traces}) != 1:
        warnings.append("grid")
    if len({(e.rate, e.denom) for t in traces for e in t.events}) > 1:
        warnings.append("mode")
    if any(not continuous(a, b) for t in traces for a, b in zip(t.events, t.events[1:])):
        warnings.append("break")
    seen = set()
    for t in traces:
        # Detect duplicate files and overlapping snapshots of the same ring.
        pairs = set(zip(t.events, t.events[1:]))
        if seen & pairs:
            warnings.append("overlap")
            break
        seen.update(pairs)
    result = dict(order="AA" if len(traces) == 2 else "ABBA", warnings=warnings,
                  eligible=[sum(e.kind <= 4 for e in t.events) for t in traces])
    for key in ("noise_dbm", "loss_pct"):
        metric = _metric(traces, result["eligible"], key == "noise_dbm")
        metric["usable"] = not warnings and not metric["warnings"]
        result[key] = metric
    result["usable"] = result["noise_dbm"]["usable"] and result["loss_pct"]["usable"]
    return result
