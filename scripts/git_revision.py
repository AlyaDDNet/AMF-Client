#!/usr/bin/env python3

import os
import subprocess
import sys
from pathlib import Path

repo_root = Path(__file__).resolve().parent.parent
git_executable = sys.argv[2] if len(sys.argv) > 2 else "git"
git_hash = os.environ.get("DDNET_GIT_SHORTREV_HASH")
try:
    git_hash = git_hash or subprocess.check_output(
        [git_executable, "-C", str(repo_root), "rev-parse", "--short=32", "HEAD"],
        stderr=subprocess.DEVNULL,
    ).decode().strip()
except (FileNotFoundError, subprocess.CalledProcessError):
    pass

definition = f'"{git_hash}"' if git_hash is not None else "0"
source = "#include <game/version.h>\nconst char *GIT_SHORTREV_HASH = " + definition + ";\n"
if len(sys.argv) > 1:
    output_path = Path(sys.argv[1])
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w", encoding="utf-8", newline="\n") as output:
        output.write(source)
else:
    sys.stdout.write(source)
