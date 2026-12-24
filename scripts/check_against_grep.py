"""Compares logarc search output with grep on random substrings of a log file.

usage: check_against_grep.py LOGARC LOGFILE [QUERIES]
"""
import random
import subprocess
import sys

exe, path = sys.argv[1], sys.argv[2]
count = int(sys.argv[3]) if len(sys.argv) > 3 else 200
lines = open(path, "rb").read().split(b"\n")
rng = random.Random(7)
checked = matched = 0
for index in ("none", "token-bloom", "token-xor", "token-inverted", "gram-xor"):
    subprocess.run([exe, "compress", path, "/tmp/check.larc", "--index", index, "--block-lines", "4096"],
                   check=True, stdout=subprocess.DEVNULL)
    for _ in range(count):
        line = rng.choice(lines)
        if len(line) < 8:
            continue
        start = rng.randrange(len(line) - 4)
        query = line[start:start + rng.randint(3, 40)]
        if query.startswith(b"--"):
            continue
        ours = subprocess.run([exe, "search", "/tmp/check.larc", query, "--line-number"], capture_output=True).stdout
        grep = subprocess.run(["grep", "-a", "-nF", "-e", query, path], capture_output=True,
                              env={"LC_ALL": "C", "PATH": "/usr/bin:/bin"}).stdout
        if ours != grep:
            sys.exit(f"MISMATCH index={index} query={query!r}")
        checked += 1
        matched += ours.count(b"\n")
print(f"{path.split('/')[-1]}: {checked} queries identical to grep, {matched} matching lines compared")
