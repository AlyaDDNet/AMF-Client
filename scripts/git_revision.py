#!/usr/bin/env python3

import os
import re
import subprocess
import sys
from pathlib import Path

repo_root = Path(__file__).resolve().parent.parent
try:
    full_hash = subprocess.check_output(
        ["git", "-C", str(repo_root), "rev-parse", "--verify", "HEAD^{commit}"],
        stderr=subprocess.DEVNULL,
        text=True,
    ).strip().lower()
    git_hash = subprocess.check_output(
        ["git", "-C", str(repo_root), "rev-parse", "--short=32", "HEAD"],
        stderr=subprocess.DEVNULL,
        text=True,
    ).strip().lower()
except (FileNotFoundError, subprocess.CalledProcessError) as Error:
    raise SystemExit("error: cannot generate the AMF Git revision without a Git checkout") from Error

override_hash = os.environ.get("DDNET_GIT_SHORTREV_HASH", "").strip().lower()
if override_hash:
    if not re.fullmatch(r"[0-9a-f]{32,64}", override_hash) or not full_hash.startswith(override_hash):
        raise SystemExit("error: DDNET_GIT_SHORTREV_HASH must match the current Git commit")

if len(git_hash) < 32 or not re.fullmatch(r"[0-9a-f]+", git_hash):
    raise SystemExit("error: Git did not produce a valid short revision hash")

source = "#include <game/version.h>\nconst char *GIT_SHORTREV_HASH = \"" + git_hash + "\";\n"
if len(sys.argv) > 1:
    output_path = Path(sys.argv[1])
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w", encoding="utf-8", newline="\n") as output:
        output.write(source)
else:
    sys.stdout.write(source)
