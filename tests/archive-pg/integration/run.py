#!/usr/bin/env python3
"""Run only against a newly initialized, disposable local PostgreSQL cluster."""
import argparse
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", action="store_true", help="explicitly opt in")
    parser.add_argument("--pg-root", required=True, type=Path,
                        help="PostgreSQL installation containing bin, include and lib")
    args = parser.parse_args()
    if not args.run:
        parser.error("this test requires --run")
    root = args.pg_root.resolve(strict=True)
    suffix = ".exe" if os.name == "nt" else ""
    initdb = root / "bin" / ("initdb" + suffix)
    pg_ctl = root / "bin" / ("pg_ctl" + suffix)
    for binary in (initdb, pg_ctl):
        if not binary.is_file():
            parser.error("missing PostgreSQL executable: " + str(binary))

    # Never inherit libpq connection settings, services, or password-file paths.
    env = {key: os.environ[key] for key in os.environ
           if not key.upper().startswith("PG")}
    temp = Path(tempfile.mkdtemp(prefix="teleforge-archive-pg-"))
    data = temp / "data"
    env["PGPASSFILE"] = str(temp / "no-password-file")
    env["PGSERVICEFILE"] = str(temp / "no-service-file")
    env["PGSYSCONFDIR"] = str(temp)
    env["PATH"] = str(root / "bin") + os.pathsep + env.get("PATH", "")
    attempted_start = False
    stopped = False

    def run(command):
        subprocess.run([str(arg) for arg in command], env=env, check=True, timeout=180)

    try:
        build = temp / "build"
        run(["cmake", "-S", Path(__file__).resolve().parent, "-B", build,
             "-DPostgreSQL_ROOT=" + str(root)])
        run(["cmake", "--build", build, "--config", "Release"])
        executable = build / "Release" / ("archive_pg_integration" + suffix)
        if not executable.is_file():
            executable = build / ("archive_pg_integration" + suffix)
        if not executable.is_file():
            raise RuntimeError("built test executable not found")
        run([initdb, "-D", data, "-U", "isolated_test", "-A", "trust",
             "--no-instructions", "--encoding=UTF8"])
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        attempted_start = True
        run([pg_ctl, "-D", data, "-l", temp / "postgres.log", "-o",
             "-h 127.0.0.1 -p " + str(port), "-w", "start"])
        run([executable, str(port), data])
    finally:
        if attempted_start and (data / "postmaster.pid").exists():
            try:
                run([pg_ctl, "-D", data, "-m", "immediate", "-w", "stop"])
                stopped = True
            except (subprocess.SubprocessError, OSError):
                print("Could not stop temporary server; preserving " + str(temp), flush=True)
                raise
        else:
            stopped = True
        if stopped:
            shutil.rmtree(temp)
            print("PASS temporary cluster and build removed", flush=True)


if __name__ == "__main__":
    main()
