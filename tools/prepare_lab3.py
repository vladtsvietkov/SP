#!/usr/bin/env python3
"""Create one isolated Wokwi run from exact firmware artifacts and recorded inputs."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import socket

ROOT = Path(__file__).resolve().parent.parent
MODES = {"S1": 1, "S2": 2, "rehearsal": 2, "S3": 3, "fault": 4, "open": 5, "restart": 1,
         "boot": 6, "nack": 7}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=MODES)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--duration-ms", type=int, required=True)
    parser.add_argument("--port", type=int, default=4449)
    parser.add_argument("--firmware", type=Path, default=ROOT / "firmware/build-product-1000")
    parser.add_argument("--fixture", type=Path, default=ROOT / "sim/chips")
    parser.add_argument("--image", type=Path)
    a = parser.parse_args()
    with socket.socket() as sock:
        sock.settimeout(.2)
        if sock.connect_ex(("127.0.0.1", a.port)) == 0:
            parser.error(f"port {a.port} is already in use")
    a.directory.mkdir(parents=True)
    out = a.directory
    for ext in ("elf", "hex", "bin"):
        shutil.copy2(a.firmware / f"firmware.{ext}", out)
    for ext in ("json", "wasm"):
        shutil.copy2(a.fixture / f"dew-stimulus.chip.{ext}", out)
    if a.image:
        shutil.copy2(a.image, out / "journal.img")
    else:
        (out / "journal.img").write_bytes(bytes(4 * 1024 * 1024))
    diagram = json.loads((ROOT / "diagram.json").read_text())
    diagram["parts"].append({"type": "chip-dew-stimulus", "id": "stimulus",
        "top": 180, "left": -220,
        "attrs": {"mode": str(MODES[a.scenario]), "durationMs": str(a.duration_ms)}})
    diagram["connections"] = [
        c for c in diagram["connections"]
        if c[0] not in {"surface:OUT", "$serialMonitor:TX"}
        and not (c[0].startswith("logic:D") and c[0][7:].isdigit())
    ]
    mapping = {
        "D0": ("nucleo:PA7", "closed_write"),
        "D1": ("nucleo:PB0.1", "sd_cs"),
        "D2": ("nucleo:PA3", "uart_rx"),
        "D3": ("stimulus:EVENT", "surface_event"),
        "D4": ("nucleo:PA1", "ntc_sample"),
        "D5": ("nucleo:PA5", "risk_led"),
        "D6": ("nucleo:PA4", "evaluate"),
    }
    if a.scenario in {"fault", "restart", "nack"}:
        mapping.update({"D0": ("nucleo:PB8", "scl"), "D1": ("nucleo:PB9", "sda"),
                        "D2": ("nucleo:PA2", "uart_tx"), "D7": ("nucleo:PA3", "uart_rx")})
    if a.scenario == "fault":
        mapping.update({"D3": ("nucleo:PA7", "closed_write"), "D6": ("nucleo:PB0.1", "sd_cs")})
    if a.scenario == "boot":
        mapping["D7"] = ("nucleo:PB9", "sda")
    for name, (pin, _) in mapping.items():
        diagram["connections"].append([f"logic:{name}", pin, "purple", []])
    for src, dst in [
        ("surface:OUT", "stimulus:NTC_IN"), ("stimulus:ADC_OUT", "nucleo:PA0"),
        ("nucleo:PA7", "stimulus:WRITE"), ("stimulus:TX", "nucleo:PA3"),
        ("stimulus:SDA", "nucleo:PB9"), ("stimulus:SCL", "nucleo:PB8"),
        ("stimulus:DHT", "nucleo:PA6"), ("stimulus:VCC", "nucleo:3V3.2"),
        ("stimulus:GND", "nucleo:GND.1"),
    ]:
        diagram["connections"].append([src, dst, "gray", []])
    (out / "diagram.json").write_text(json.dumps(diagram, ensure_ascii=False, indent=2) + "\n")
    (out / "wokwi.toml").write_text(f"""[wokwi]
version = 1
firmware = 'firmware.hex'
elf = 'firmware.elf'
vcdFile = 'raw.vcd'
rfc2217ServerPort = {a.port}

[[sdcard]]
part = 'storage'
image = 'journal.img'
size = '4M'
writeback = true

[[chip]]
name = 'dew-stimulus'
binary = 'dew-stimulus.chip.wasm'
""")
    inputs = {"scenario": a.scenario, "duration_ms": a.duration_ms, "rfc2217": a.port,
        "expected_clock_hz": 48000000, "expected_baud": 115200,
        "board": "Nucleo-C031C6", "ambient_C": 24, "relative_humidity": 60,
        "surface_nominal_C": 24, "pressure_Pa": 101325,
        "fixture": "warm uses NTC_OUT via analog passthrough; cold DAC 3.122 V on a virtual 5 V ADC scale",
        "capture": {name: meaning for name, (_, meaning) in mapping.items()},
        "sha256": {p.name: sha(p) for p in out.iterdir() if p.is_file()}}
    (out / "inputs.json").write_text(json.dumps(inputs, ensure_ascii=False, indent=2) + "\n")
    (out / "DewWindow-run.code-workspace").write_text(json.dumps({
        "folders": [{"name": "DewWindow-" + a.scenario, "path": "."}],
        "settings": {"window.title": f"DewWindow-{a.scenario} — ${{activeEditorShort}}"},
    }) + "\n")
    print(f"{a.scenario}: port {a.port}, ELF {inputs['sha256']['firmware.elf']}")


if __name__ == "__main__":
    main()
