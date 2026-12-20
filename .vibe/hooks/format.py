#!/usr/bin/env python3
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def _clang_env():
    env = os.environ.copy()
    parts = env.get("LD_LIBRARY_PATH", "").split(os.pathsep)
    kept = [part for part in parts if part and not ("mistral-vibe-code" in part and part.endswith("/_internal"))]
    if kept:
        env["LD_LIBRARY_PATH"] = os.pathsep.join(kept)
    else:
        env.pop("LD_LIBRARY_PATH", None)
    return env


def main():
    payload = json.load(sys.stdin)
    if payload.get("tool_status") != "success":
        return
    tool_input = payload.get("tool_input") or {}
    name = tool_input.get("file_path") or tool_input.get("path")
    if not isinstance(name, str) or not name.endswith((".hpp", ".cpp")):
        return
    root = Path(__file__).resolve().parents[2]
    file = Path(name).resolve()
    try:
        file.relative_to(root)
    except ValueError:
        return
    if not file.is_file():
        return
    clang = shutil.which("clang-format-19") or shutil.which("clang-format")
    if not clang:
        print("clang-format is missing; nothing was formatted. Ask the user to install it (AGENTS.md, Definition of done).", file=sys.stderr)
        raise SystemExit(2)
    env = _clang_env()
    result = subprocess.run([clang, "-i", str(file)], env=env)
    if result.returncode:
        print(f"clang-format failed on {file}", file=sys.stderr)
        raise SystemExit(2)
    version = subprocess.run([clang, "--version"], env=env, capture_output=True, text=True)
    match = re.search(r"version (\d+)", version.stdout)
    major = match.group(1) if match else "unknown"
    session = re.sub(r"[^A-Za-z0-9_.-]", "_", payload.get("session_id", ""))
    mark = Path(tempfile.gettempdir()) / f"format-hook-{session}"
    if major != "19" and session and not mark.exists():
        mark.touch()
        print(json.dumps({"hook_specific_output": {"additional_context":
            f"formatted with clang-format {major}; the project uses 19. Ask the user to install clang-format 19."}}))


if __name__ == "__main__":
    main()
