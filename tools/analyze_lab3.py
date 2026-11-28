#!/usr/bin/env python3
"""Audit native VCD timing and decode the real SD journal independently of the MCU."""
import argparse
import bisect
import hashlib
import json
from pathlib import Path
import re
import statistics
import struct
import zlib


def stats(values):
    a = sorted(values)
    if not a:
        return {"n": 0}
    return {"n": len(a), "min": a[0], "mean": statistics.fmean(a),
            "p99": a[(99 * len(a) - 1)//100], "max": a[-1]}


def vcd(path, mapping):
    names, edges, levels = {}, {}, {}
    stamp = 0
    with path.open() as f:
        for line in f:
            s = line.strip()
            if s.startswith("$var"):
                _, _, width, symbol, name, *_ = s.split()
                if width == "1" and name in mapping:
                    names[symbol] = mapping[name]
                    edges[mapping[name]] = []
            elif s.startswith("#"):
                stamp = int(s[1:])
            elif s and s[0] in "01" and s[1:] in names:
                symbol = s[1:]
                level = int(s[0])
                if levels.get(symbol) != level:
                    edges[names[symbol]].append((stamp, level))
                    levels[symbol] = level
    return stamp, edges


def pulses(edges, high=1):
    start = None
    out = []
    for t, level in edges:
        if level == high:
            start = t
        elif start is not None:
            out.append((start, t))
            start = None
    return out


def images(path):
    data = path.read_bytes()
    closed = {}
    opens = []
    valid = []
    for sector in range(2048,2114):
        b = data[sector*512:(sector+1)*512]
        if len(b) != 512:
            continue
        magic, seq, ident, start, duration, peak, flags, crc = struct.unpack_from("<8I",b)
        marker = struct.unpack_from("<I",b,508)[0]
        if (magic != 0x31574544 or not seq or not ident or flags & ~31 or
                crc != zlib.crc32(b[:28]) or marker != (0x4b4f5744^seq)):
            continue
        row = dict(sector=sector,sequence=seq,id=ident,start=start,duration=duration,
                   peak=peak,flags=flags,crc32=f"{crc:08x}")
        valid.append(row)
        if sector >= 2112 and flags & 16:
            opens.append(row)
        if sector < 2112 and not flags & 16 and (ident-1)%32 == (sector-2048)//2:
            i = (sector-2048)//2
            if i not in closed or seq > closed[i]["sequence"]:
                closed[i] = row
    return {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data), "valid_slots": valid,
            "closed": sorted(closed.values(),key=lambda x:x["id"]),
            "latest_open": max(opens,key=lambda x:x["sequence"]) if opens else None}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("directory", type=Path)
    p.add_argument("--end-ms", type=int, help="Limit derived metrics to this native VCD time; preserve full capture metadata")
    a = p.parse_args()
    root = a.directory
    cfg = json.loads((root/"inputs.json").read_text())
    raw = root/"raw.vcd"
    end, signals = vcd(raw,cfg["capture"])
    measurement_end = end
    if a.end_ms is not None:
        measurement_end = min(end,a.end_ms*1000000)
        signals = {name:[(t,level) for t,level in edges if t<=measurement_end]
                   for name,edges in signals.items()}
    adc = pulses(signals.get("ntc_sample",[]))
    evaluate = [t for t,l in signals.get("evaluate",[]) if l]
    eval_ends = [b for _,b in pulses(signals.get("evaluate",[]))]
    led = [t for t,l in signals.get("risk_led",[]) if l]
    event = [t for t,l in signals.get("surface_event",[]) if l and t>5e9]
    writes = pulses(signals.get("closed_write",[]))
    cs = pulses(signals.get("sd_cs",[]),0)
    write_starts = [a for a,b in writes]
    cs_starts = [a for a,b in cs]
    uart_tx = signals.get("uart_tx", [])
    bit_ns = 1e9 / cfg["expected_baud"]
    uart_single_bits = [(b-a)/1000 for (a,_),(b,_) in zip(uart_tx, uart_tx[1:])
                        if .8 * bit_ns <= b-a <= 1.2 * bit_ns]
    rx = [t for t,l in signals.get("uart_rx",[]) if l]
    uart_during_write = sum(bisect.bisect_left(rx,b)-bisect.bisect_left(rx,a) for a,b in writes)
    pairs = []
    for t in event:
        i = bisect.bisect_left(led,t)
        j = bisect.bisect_right(write_starts,t)-1
        k = bisect.bisect_right(cs_starts,t)-1
        if i < len(led) and led[i]-t < 2_000_000_000:
            pairs.append({"event_ns":t,"led_ns":led[i],"latency_us":(led[i]-t)/1000,
                          "during_close_write":j>=0 and t < writes[j][1],
                          "during_cs_low":k>=0 and t < cs[k][1]})
    after_sample = []
    after_sample_end = []
    for _, stop in adc:
        j = bisect.bisect_left(evaluate,stop)
        if j < len(evaluate):
            after_sample.append((evaluate[j]-stop)/1000)
        j = bisect.bisect_left(eval_ends,stop)
        if j < len(eval_ends):
            after_sample_end.append((eval_ends[j]-stop)/1000)
    outcome = {"vcd_sha256": hashlib.sha256(raw.read_bytes()).hexdigest(),
        "vcd_duration_ms":end/1e6,"measurement_window_ms":[0,measurement_end/1e6],
        "capture_mapping":cfg["capture"],
        "edges":{k:len(v) for k,v in signals.items()},
        "adc_us":stats([(b-a)/1000 for a,b in adc]),
        "adc_period_us":stats([(b[0]-a[0])/1000 for a,b in zip(adc,adc[1:])]),
        "adc_to_eval_start_us":stats(after_sample),
        "adc_to_eval_end_us":stats(after_sample_end),
        "sd_closed_write_us":stats([(b-a)/1000 for a,b in writes]),
        "uart_tx_single_bit_us":stats(uart_single_bits),
        "uart_rx_rises_during_write":uart_during_write,
        "surface_to_led_us":stats([x["latency_us"] for x in pairs]),
        "overlap_surface_to_led_us":stats([x["latency_us"] for x in pairs
                                           if x["during_close_write"] and x["during_cs_low"]]),
        "event_pairs":pairs,"sd_image":images(root/"journal.img")}
    result = root / f"{cfg['scenario']}.result.json"
    if result.exists():
        run = json.loads(result.read_text())
        if run["exports"]:
            final = run["exports"][-1]["rows"]
            keys = ("id","start","duration","peak","flags")
            signature = lambda rows: [tuple(r[k] for k in keys) for r in rows]
            outcome["final_export_matches_image"] = signature(final) == signature(outcome["sd_image"]["closed"])
    (root/"capture.result.json").write_text(json.dumps(outcome,indent=2)+"\n")
    print(json.dumps({k:v for k,v in outcome.items() if k not in ("event_pairs","sd_image")},indent=2))


if __name__ == "__main__":
    main()
