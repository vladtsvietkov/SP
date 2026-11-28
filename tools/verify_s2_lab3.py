#!/usr/bin/env python3
"""Check duration, health, and the persisted episode set of one DewWindow S2."""
import argparse
import hashlib
import json
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--rehearsal", action="store_true",
                        help="Validate the named >=3 minute rehearsal, never an hour S2")
    args = parser.parse_args()
    root = args.directory

    def load(name):
        return json.loads((root/name).read_text())

    config = load("inputs.json")
    scenario = "rehearsal" if args.rehearsal else "S2"
    assert config["scenario"] == scenario
    minimum = 180000 if args.rehearsal else 3600000
    run = load(scenario+".result.json")
    capture = load("capture.result.json")
    stage = load("stage-complete.json")
    digest = hashlib.sha256((root/"firmware.elf").read_bytes()).hexdigest()
    closed = capture["sd_image"]["closed"]
    first, last = run["first_live"], run["last_live"]
    expected_starts = list(range(20000, config["duration_ms"]-21000, 120000))
    expected_ids = list(range(1,len(expected_starts)+1))
    clock = run["last_clock"] or {}
    family = config.get("build_id", run.get("expected_build", "")).split("-")[0]
    expected_tasks = {
        "lab4": {"ntc", "bmp", "dht", "app", "sd", "IDLE"},
        "lab5": {"Output", "BMP", "Control", "NTC", "DHT", "IDLE"},
    }.get(family, set())
    os_metrics = run.get("os_metrics") or {}
    if family == "lab4":
        kernel_ok = os_metrics.get("sample_lost") == 0
    elif family == "lab5":
        kernel_ok = (os_metrics.get("ticks", 0) > 0 and os_metrics.get("tick_hz") == 1000
                     and os_metrics.get("stack_check") == 2)
    else:
        kernel_ok = True
    check = {
        "duration":run["mcu_elapsed_ms"] >= minimum,
        "single_clock_sequence":run["continuous"] and len(run["banners"]) == 1
            and bool(first and last and first["n"] == 1
                     and last["n"]-first["n"] == run["gap_ms"]["n"]),
        "stable_sensor_and_io_health":run["s2_nominal_health"],
        "identity":run["firmware_identity_ok"] and
            digest == run["elf_sha256"] == config["sha256"]["firmware.elf"] == stage["elf_sha256"],
        "capture_complete":capture["vcd_duration_ms"] >= config["duration_ms"],
        "export_matches_media":capture.get("final_export_matches_image") is True,
        "expected_ids":[r["id"] for r in closed] == expected_ids[-32:],
        "plausible_episodes":len(closed) == min(len(expected_starts),32)
            and all(abs(row["start"]-t) <= 1000 and 24000 <= row["duration"] <= 26000
                    and row["peak"] >= 100 and row["flags"] == 7
                    for row,t in zip(closed,expected_starts[-32:])),
        "memory":bool(run["memory"] and run["memory"]["heap"] == 0
                    and run["memory"]["stack"] < run["memory"]["reserve"]
                    and clock.get("heap") == 0),
        "final_statistics":bool(run["stats"] and run["periods"]),
        "task_stacks":not expected_tasks or (
            set(run["tasks"]) == expected_tasks
            and all(0 < t["free_words"] <= t["reserve_words"]
                    for t in run["tasks"].values())),
        "kernel_health":not expected_tasks or (kernel_ok and os_metrics.get("heap") == 0),
    }
    acquisition = ("duration","single_clock_sequence","identity","capture_complete")
    valid_capture = all(check[name] for name in acquisition)
    result = {"scenario":scenario,"minimum_mcu_ms":minimum,
              "establishes_hour_S2":not args.rehearsal and valid_capture,
              "valid":all(check.values()),"valid_capture":valid_capture,
              "checks":check,"elf_sha256":digest,
              "mcu_elapsed_ms":run["mcu_elapsed_ms"],"expected_episodes":len(expected_ids),
              "persisted_episodes":len(closed),"native_vcd_ms":capture["vcd_duration_ms"]}
    (root/(scenario+".validation.json")).write_text(json.dumps(result,indent=2)+"\n")
    print(json.dumps(result,indent=2))
    return 0 if result["valid"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
