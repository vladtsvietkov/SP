#!/usr/bin/env python3
"""Measure UART RX LF to TX start directly in the native VCD of the fault run."""
import argparse
from bisect import bisect_left, bisect_right
import json
from pathlib import Path
import re
from statistics import fmean

from analyze_lab3 import stats, vcd


def decode(edges, bit_ns):
    stamps, levels = zip(*edges)
    skip_until = 0

    def read_at(t):
        return levels[bisect_right(stamps, t)-1]

    line = bytearray()
    first = None
    rows = []
    for i, (start, level) in enumerate(edges):
        if i == 0 or level or start < skip_until:
            continue
        if read_at(start + .5*bit_ns) != 0 or read_at(start + 9.5*bit_ns) != 1:
            continue
        value = sum(read_at(start + (n+1.5)*bit_ns) << n for n in range(8))
        skip_until = start + 9.75*bit_ns
        if first is None:
            first = start
        if value == 10:
            rows.append((first, start+9.5*bit_ns, line.decode("ascii", errors="replace").strip()))
            line.clear()
            first = None
        else:
            line.append(value)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    a = parser.parse_args()
    root = a.directory
    cfg = json.loads((root/"inputs.json").read_text())
    stop, signals = vcd(root/"raw.vcd", cfg["capture"])
    bit = 1e9/cfg["expected_baud"]
    rx = decode(signals["uart_rx"], bit)
    tx = decode(signals["uart_tx"], bit)
    _, rx_limits, _ = next(row for row in rx if row[2] == "limits")
    tx_limits = next(row for row in tx if row[2].startswith("LIMITS "))
    offset = rx_limits - 1000*int(re.search(r"\blf_us=(\d+)",tx_limits[2])[1])
    stamps = [row[1] for row in rx]
    raw = json.loads((root/"fault.result.json").read_text())

    def nearest(predicted):
        j = bisect_left(stamps,predicted)
        return min((k for k in (j-1,j) if 0 <= k < len(stamps)),
                   key=lambda k: abs(stamps[k]-predicted))

    # The emulator clock and HAL clock have a small linear scale difference.
    # At <=20 Hz the input lines are separated enough for unique calibration.
    anchors = []
    for row in raw["replies"]:
        t = row["lf_us"]
        if row["kind"] != "STATUS" or not 60_000_000 <= t < 139_000_000:
            continue
        expected = 1000*t + offset
        i = nearest(expected)
        if rx[i][2] == "status" and abs(stamps[i]-expected) <= 7_000_000:
            anchors.append((t,stamps[i]))
    if len(anchors) < 30:
        raise ValueError("Insufficient low-rate UART anchors to calibrate the two clocks")
    mean_x,mean_y = map(fmean,zip(*anchors))
    slope = (sum((x-mean_x)*(y-mean_y) for x,y in anchors)
             / sum((x-mean_x)**2 for x,_ in anchors))
    intercept = mean_y - slope*mean_x

    def native(lf_us):
        return slope*lf_us+intercept

    replies = []
    for first_tx, _, line in tx:
        match = re.search(r"\blf_us=(\d+) reply_us=(\d+)\b", line)
        if not match:
            continue
        predicted = native(int(match[1]))
        i = nearest(predicted)
        # At 1..20 Hz commands are separated by >=50 ms. A 2 ms window
        # tolerates the measured sub-tick LF timestamp phase error while
        # remaining far below half the spacing. Keep the stricter window
        # for dense traffic, where nearest-neighbour matches can be ambiguous.
        tolerance = 2000000 if 60e9 <= predicted < 140e9 else 200000
        if abs(stamps[i]-predicted) > tolerance or first_tx < stamps[i]:
            continue
        replies.append({"rx_end_ns": stamps[i], "tx_start_ns": first_tx,
                        "wire_us": (first_tx-stamps[i])/1000, "log_us": int(match[2]),
                        "rx": rx[i][2], "tx": line.split()[0],
                        "match_error_ns": stamps[i]-predicted,
                        "matching_tolerance_ns": tolerance})
    ramp = []
    for i, frequency in enumerate((1,5,10,20,50,100)):
        lower, upper = (60+20*i)*1e9, (80+20*i)*1e9
        expected = [x for x in rx if lower <= x[1] < upper and x[2] == "status"]
        observed = [r for r in replies if lower <= r["rx_end_ns"] < upper and r["tx"] == "STATUS"]
        result_rows = [r for r in raw["replies"] if lower <= native(r["lf_us"]) < upper]
        status_rows = [r for r in result_rows if r["kind"] == "STATUS"]
        ramp.append({"hz": frequency,"scheduled_commands":20*frequency,
                     "whole_window_on_wire":stop >= upper,"commands_on_wire":len(expected),
                     "matched_status":len(observed),"status_on_rfc2217":len(status_rows),
                     "reply_mcu_us":stats([r["reply_us"] for r in status_rows]),
                     "reply_wire_us":stats([r["wire_us"] for r in observed])})
    result = {"vcd_end_ms":stop/1e6, "rx_decoded_lines":len(rx), "tx_decoded_lines":len(tx),
              "time_offset_ns_at_limits":offset,
              "matching_tolerance_ns":{"low_rate_60_140s":2000000,"other":200000},
              "fit": {"native_ns_per_mcu_us":slope,"intercept_ns":intercept,"anchors":len(anchors)},
              "all_wire_us":stats([r["wire_us"] for r in replies]),
              "wire_minus_log_us":stats([r["wire_us"]-r["log_us"] for r in replies]),
              "ramp":ramp, "replies":replies}
    (root/"uart-wire.result.json").write_text(json.dumps(result,indent=2)+"\n")
    print(json.dumps({k:v for k,v in result.items() if k != "replies"},indent=2))


if __name__ == "__main__":
    main()
