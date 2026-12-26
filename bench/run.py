#!/usr/bin/env python3
"""Times the same programs in Ondra and other languages: python3 bench/run.py

Each number is the best of 5 runs, start-up included (Python: 1 run, it is slow).
Every program must print the same answer, or the run stops. Languages that are
not installed are skipped.
"""
import os, shutil, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

here = os.path.dirname(os.path.abspath(__file__))
tmp = tempfile.mkdtemp()
LANGS = {
    "Ondra": ("ondra", [os.path.join(here, "..", "ondrac"), "build", "{src}", "-o", "{exe}"]),
    "C": ("c", ["clang", "-O2", "{src}", "-o", "{exe}"]),
    "Rust": ("rs", ["rustc", "-O", "{src}", "-o", "{exe}"]),
    "Go": ("go", ["go", "build", "-o", "{exe}", "{src}"]),
    "Node.js": ("js", None),
    "Python": ("py", None),
}
RUNNER = {"js": "node", "py": sys.executable}

def timed(cmd):
    t = time.perf_counter()
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    return time.perf_counter() - t, out

results, answers = {}, {}
for bench in ("fib", "primes", "lists"):
    for lang, (ext, build) in LANGS.items():
        src, exe = f"{here}/{bench}/main.{ext}", f"{tmp}/{bench}-{ext}"
        if not shutil.which(build[0] if build else RUNNER[ext]):
            continue
        if build:
            subprocess.run([a.format(src=src, exe=exe) for a in build], check=True, capture_output=True)
        cmd = [exe] if build else [RUNNER[ext], src]
        if ext == "py":
            continue
        runs = [timed(cmd) for _ in range(6)][1:]
        results[bench, lang] = min(r[0] for r in runs)
        answers.setdefault(bench, runs[0][1])
        assert runs[0][1] == answers[bench], f"{lang} disagrees on {bench}"
with ThreadPoolExecutor(3) as pool:  # after the others, so it cannot slow them down
    for bench, (secs, out) in zip(answers, pool.map(
            lambda b: timed([sys.executable, f"{here}/{b}/main.py"]), answers)):
        assert out == answers[bench], f"Python disagrees on {bench}"
        results[bench, "Python"] = secs
shutil.rmtree(tmp)

print("| Seconds, lower is better | " + " | ".join(LANGS) + " |")
print("|---" * (len(LANGS) + 1) + "|")
for bench in answers:
    row = [f"{results[bench, l]:.2f}" if (bench, l) in results else "-" for l in LANGS]
    print(f"| {bench} | " + " | ".join(row) + " |")
