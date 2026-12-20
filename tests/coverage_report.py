"""Measure executable source lines hit by the C tests. Requires GNU GCC/gcov 11+."""
from pathlib import Path
from tempfile import TemporaryDirectory
import gzip
import json
import os
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
gcc = os.getenv("COVERAGE_CC", "gcc")
gcov = os.getenv("COVERAGE_GCOV", "gcov")
if not shutil.which(gcov) or not shutil.which(gcc) or "clang" in subprocess.check_output([gcc, "--version"], text=True).lower():
    sys.exit("Use GNU GCC and matching gcov. See docs/TESTING.md for macOS.")
lines = {}
covered = {}
with TemporaryDirectory() as tmp:
    work = Path(tmp).resolve()
    for name in ("server", "client", "common", "tests"):
        shutil.copytree(root / name, work / name,
                        ignore=shutil.ignore_patterns("__pycache__", "*.gcda", "*.gcno"))
    shutil.copy(root / "Makefile", work)
    subprocess.run(["make", "-s", "test-c", "all",
                    "CC=" + gcc + " --coverage -fprofile-update=atomic"], cwd=work, check=True)
    notes = sorted((work / "build").glob("*.gcno"))
    # Include unexecuted production programs in the denominator as well.
    result = subprocess.run([gcov, "-j", *map(str, notes)], cwd=work,
                            text=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    for message in result.stderr.splitlines():
        if "assuming not executed" not in message:
            print(message, file=sys.stderr)
    result.check_returncode()
    for report in work.glob("*.gcov.json.gz"):
        with gzip.open(report) as stream:
            for file in json.load(stream)["files"]:
                path = (work / file["file"]).resolve()
                if path.parent not in (work / "common", work / "client", work / "server"):
                    continue
                name = str(path.relative_to(work))
                hits = lines.setdefault(name, set())
                for entry in file["lines"]:
                    key = entry["line_number"]
                    hits.add(key)
                    if entry["count"] > 0:
                        covered.setdefault(name, set()).add(key)
    expected = {str(p.relative_to(work)) for d in ("server", "client", "common")
                for p in (work / d).glob("*.c")}
    if expected - lines.keys():
        sys.exit("Missing files: " + str(expected - lines.keys()))

rows = ["Source | Lines hit | Executable | Line coverage", "---|---:|---:|---:"]
for name in sorted(lines):
    total = len(lines[name])
    if total:
        hit = len(covered.get(name, set()))
        rows.append(f"{name} | {hit} | {total} | {100 * hit / total:.2f}%")
hit = sum(map(len, covered.values()))
total = sum(map(len, lines.values()))
rows.append(f"**Total** | {hit} | {total} | **{100 * hit / total:.2f}%**")
report = "\n".join(rows) + "\n"
print(report)
(root / "build").mkdir(exist_ok=True)
(root / "build/coverage.md").write_text(report)
if hit * 10 <= total * 9:
    sys.exit("Line coverage must exceed 90%.")
