#!/usr/bin/env python3
"""Hash exact build inputs, without changing Git or including generated output."""
import argparse
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--manifest", type=Path)
args = parser.parse_args()
paths = [root / "Makefile", root / "docker/Dockerfile"]
paths += [p for p in (root / "firmware").rglob("*")
          if p.is_file() and not any(part.startswith("build") for part in p.relative_to(root / "firmware").parts)]
files = {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
         for p in sorted(paths)}
digest = hashlib.sha256(json.dumps(files,sort_keys=True).encode()).hexdigest()
name = "lab4-" + digest[:16]
if args.manifest:
    args.manifest.write_text(json.dumps({"id":name,"input_sha256":digest,"files":files},
                                         indent=2) + "\n")
print(name)
