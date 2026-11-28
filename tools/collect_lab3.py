#!/usr/bin/env python3
"""Collect one continuous DewWindow stream and validate it on the MCU clock."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import time
import serial


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save(path, value):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n")
    tmp.replace(path)


def summary(values):
    if not values:
        return {"n": 0}
    order = sorted(values)
    return {"n": len(order), "min": order[0], "mean": statistics.fmean(order),
            "p99": order[(99 * len(order) - 1) // 100], "max": order[-1]}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("directory", type=Path)
    p.add_argument("--attach-seconds", type=int, default=110)
    p.add_argument("--idle-seconds", type=int, default=55)
    p.add_argument("--minimum-ms", type=int)
    p.add_argument("--expected-build", default="lab3-local")
    args = p.parse_args()
    root = args.directory
    cfg = json.loads((root / "inputs.json").read_text())
    scenario = cfg["scenario"]
    minimum = args.minimum_ms or (3600000 if scenario == "S2" else cfg["duration_ms"] - 1000)
    outfile = root / f"{scenario}.result.json"
    result = {"scenario": scenario, "pid": os.getpid(), "start_utc": utc(), "minimum_mcu_ms": minimum,
              "expected_build": args.expected_build, "elf_sha256": cfg["sha256"]["firmware.elf"]}
    assert hashlib.sha256((root / "firmware.elf").read_bytes()).hexdigest() == result["elf_sha256"]
    stream = None
    first = last = first_clock = last_clock = None
    last_activity = time.monotonic()
    last_receive_utc = None
    previous_progress = -30000
    states, commits, replies, errors, rows, exports = [], [], [], [], [], []
    periods, stats, memory, health = {}, {}, {}, {}
    tasks, os_metrics = {}, {}
    banners, identities, bad = [], [], []
    gaps, latencies = [], []
    wall_gaps_ms = []
    last_live_arrival = None
    result["continuous"] = False
    save(root / "session.json", result)
    try:
        limit = time.monotonic() + args.attach_seconds
        while stream is None:
            try:
                stream = serial.serial_for_url(f"rfc2217://127.0.0.1:{cfg['rfc2217']}",
                                               baudrate=115200, timeout=.5)
            except (OSError, serial.SerialException):
                if time.monotonic() > limit:
                    raise
                time.sleep(.4)
        result["connected_utc"] = utc()
        last_activity = time.monotonic()
        pending = b""
        with (root / "raw-uart.log").open("xb", buffering=0) as raw:
            while True:
                data = stream.read(max(1, stream.in_waiting))
                if not data:
                    if time.monotonic() - last_activity > args.idle_seconds:
                        raise RuntimeError("UART stopped producing bytes")
                    continue
                raw.write(data)
                last_activity = time.monotonic()
                last_receive_utc = utc()
                pending += data
                while b"\n" in pending:
                    part, pending = pending.split(b"\n", 1)
                    line = part.decode("ascii", errors="replace").strip()
                    tokens = line.split()
                    if not tokens:
                        continue
                    values = {k: int(v) for k,v in re.findall(r"\b(\w+)=(-?\d+)(?= |$)", line)}
                    head = tokens[0]
                    if head == "FATAL":
                        bad.append({"fatal":line})
                        raise StopIteration
                    elif head == "TASK":
                        task_name = re.search(r"\bname=(\S+)",line)
                        if task_name:
                            tasks[task_name.group(1)] = values
                    elif head == "OS":
                        os_metrics = values
                    if head == "BOOT":
                        banners.append(line)
                        if last:
                            bad.append("new BOOT after LIVE")
                    if head == "BUILD":
                        identities.append(line)
                    if head == "LIVE" and {"ms", "n", "valid", "drop", "ore", "sd_err"} <= values.keys():
                        arrival = time.monotonic()
                        if last_live_arrival is not None:
                            wall_gaps_ms.append(round(1000*(arrival-last_live_arrival),3))
                        last_live_arrival = arrival
                        if first is None:
                            first = values
                        if last is not None:
                            gaps.append(values["ms"] - last["ms"])
                            if values["n"] != last["n"] + 1 or not 0 < gaps[-1] <= 2000:
                                bad.append({"previous":last,"next":values})
                        last = values
                        for field in ("errors","ore","drop","sd_err","lost"):
                            health[field] = max(health.get(field,0), values.get(field,0))
                        health["invalid_after_5s"] = health.get("invalid_after_5s",0) + (
                            values["ms"] > 5000 and values["valid"] != 7)
                        elapsed = last["ms"] - first["ms"]
                        if elapsed >= previous_progress + 30000:
                            save(root/"progress.json",{"mcu_elapsed_ms":elapsed,"live":last,"utc":utc(),
                                "mcu_delta_ms":last["ms"]-first["ms"],"bad_gaps":len(bad)})
                            previous_progress = elapsed
                        if values["ms"] >= cfg["duration_ms"] + 10000:
                            bad.append("final END/statistics missing at MCU stop margin")
                            raise StopIteration
                    elif head == "CLOCK" and "wraps" in values:
                        first_clock = first_clock or values
                        if last_clock:
                            actual = (values["us"]-last_clock["us"]) & 0xffffffff
                            expected = 1000*(values["ms"]-last_clock["ms"])
                            if expected <= 0 or abs(actual-expected) > 3000:
                                bad.append({"clock_previous":last_clock,"clock_next":values})
                        last_clock = values
                        if values.get("busy_pm",0) > 1000:
                            bad.append({"invalid_busy_permille":values})
                        if values.get("tx_err"):
                            health["tx_err"] = values["tx_err"]
                    elif head == "STATE":
                        states.append(values)
                    elif head == "SD":
                        commits.append(values)
                    elif head == "PERIOD" and len(tokens)>1:
                        periods[tokens[1]] = values
                    elif head == "STAT" and len(tokens)>1:
                        stats[tokens[1]] = values
                        if values.get("max",0) >= 0x80000000:
                            bad.append({"invalid_duration":line})
                    elif head == "MEM":
                        memory = values
                    elif head == "EPISODES":
                        rows = []
                    elif head == "EP":
                        rows.append(values)
                    elif head == "END":
                        exports.append({"summary":values,"rows":rows})
                        if last and first and last["ms"] >= cfg["duration_ms"] + 3000 and stats:
                            raise StopIteration
                    elif head == "SENSOR":
                        errors.append({"sensor":tokens[1],**values})
                    if "reply_us" in values:
                        replies.append({"kind":head,**values})
                        latencies.append(values["reply_us"])
    except StopIteration:
        pass
    except (OSError, serial.SerialException, RuntimeError) as e:
        result["transport_error"] = str(e)
    finally:
        if stream:
            stream.close()
    elapsed = last["ms"] - first["ms"] if first and last else 0
    expected = f"id={args.expected_build} "
    identity_ok = any(expected in line for line in banners+identities)
    result.update({"finish_utc":utc(),"last_receive_utc":last_receive_utc,
        "first_live":first,"last_live":last,"mcu_elapsed_ms":elapsed,
        "first_clock":first_clock,"last_clock":last_clock,"gap_ms":summary(gaps),"gaps_or_resets":bad,
        "diagnostic_host_live_gap_ms":summary(wall_gaps_ms),
        "firmware_identity_ok":identity_ok,"banners":banners,"identities":identities,
        "periods":periods,"stats":stats,"memory":memory,"health":health,"states":states,
        "tasks":tasks,"os_metrics":os_metrics,
        "sd_commits":commits,"sensor_status_changes":errors,"reply_us":summary(latencies),
        "replies":replies,"exports":exports})
    result["continuous"] = elapsed >= minimum and not bad and identity_ok and "transport_error" not in result
    result["s2_nominal_health"] = result["continuous"] and not any(health.values())
    save(outfile,result)
    print(f"{scenario}: MCU {elapsed} ms; continuity={result['continuous']}; {outfile.name}")
    return 0 if result["continuous"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
