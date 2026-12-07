#!/usr/bin/env python3
"""Real-binary test for the resident index worker (CBM_RESIDENT_WORKER=1).

Starts an isolated daemon with the flag on, indexes a tiny repository, then
runs two fast incremental refreshes, each after adding a new function. The
second refresh must reuse the resident worker (daemon.resident.reuse and
index.worker.resident.job seq=2 in the logs) and both new functions must be
in the graph afterwards. A third run with the flag off must log no resident
marks at all.

usage: test_resident_worker.py <codebase-memory-mcp exe>
"""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

TIMEOUT = 120


class Failure(RuntimeError):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


def cli(exe, env, tool, args):
    proc = subprocess.run(
        [exe, "cli", tool, json.dumps(args)],
        env=env,
        capture_output=True,
        text=True,
        timeout=TIMEOUT,
    )
    check(proc.returncode == 0, f"{tool} rc={proc.returncode}: {proc.stderr[-2000:]}")
    return proc.stdout


def read_text(path):
    try:
        return Path(path).read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def all_logs(cache):
    logs = Path(cache) / "logs"
    text = []
    if logs.is_dir():
        # cbm-daemon.log plus the kept .worker-log-* files (CBM_PROFILE=1).
        for path in sorted(logs.rglob("*")):
            if path.is_file():
                text.append(read_text(path))
    return "\n".join(text)


def has_function(exe, env, project, name):
    out = cli(exe, env, "search_graph", {"project": project, "name_pattern": f"^{name}$"})
    return name in out


def run(exe, resident):
    root = Path(tempfile.mkdtemp(prefix="cbm-rw-"))
    try:
        repo = root / "rep"
        repo.mkdir()
        # The daemon endpoint needs an existing runtime dir.
        (root / "rt").mkdir()
        (root / "cache").mkdir()
        (repo / "main.c").write_text("int base_fn(void) { return 1; }\n", encoding="utf-8")
        env = dict(os.environ)
        env.update(
            {
                "CBM_CACHE_DIR": str(root / "cache"),
                "CBM_RUNTIME_DIR": str(root / "rt"),
                "CBM_LOG_LEVEL": "info",
                # Keeps the worker log so the worker-side seq mark is readable.
                "CBM_PROFILE": "1",
            }
        )
        env.pop("CBM_RESIDENT_WORKER", None)
        if resident:
            env["CBM_RESIDENT_WORKER"] = "1"
        subprocess.run([exe, "daemon", "start"], env=env, capture_output=True, timeout=TIMEOUT)
        try:
            time.sleep(2)
            cli(exe, env, "index_repository", {"repo_path": str(repo), "mode": "full"})
            projects = cli(exe, env, "list_projects", {})
            project = None
            for line in projects.replace('"', " ").replace(",", " ").split():
                if "rep" in line and "cbm-rw-" in line:
                    project = line.strip()
                    break
            check(project, f"project not listed: {projects[:500]}")
            for n in (1, 2):
                with (repo / "main.c").open("a", encoding="utf-8") as stream:
                    stream.write(f"int added_fn_{n}(void) {{ return {n + 1}; }}\n")
                cli(exe, env, "index_repository", {"repo_path": str(repo), "mode": "fast"})
            for name in ("base_fn", "added_fn_1", "added_fn_2"):
                check(has_function(exe, env, project, name), f"{name} missing from graph")
        finally:
            subprocess.run([exe, "daemon", "stop"], env=env, capture_output=True, timeout=TIMEOUT)
            time.sleep(1)
        logs = all_logs(root / "cache")
        if resident:
            check("daemon.resident.spawn" in logs, "no daemon.resident.spawn mark")
            check("daemon.resident.reuse" in logs, "no daemon.resident.reuse mark")
            check(logs.count("index.supervisor.resident_job_done") >= 2,
                  "fewer than two resident jobs completed")
            check("seq=2" in logs and "index.worker.resident.job" in logs,
                  "no index.worker.resident.job seq=2 mark")
            check("daemon.resident.fallback" not in logs, "unexpected resident fallback")
        else:
            for mark in ("daemon.resident.", "index.worker.resident.", "resident_job_done"):
                check(mark not in logs, f"{mark} logged with the flag off")
        print(f"ok resident={int(resident)}")
    except Failure:
        print(f"kept scratch dir for inspection: {root}")
        raise
    shutil.rmtree(root, ignore_errors=True)


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    exe = os.path.abspath(sys.argv[1])
    try:
        run(exe, True)
        run(exe, False)
    except Failure as error:
        print(f"FAIL: {error}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
