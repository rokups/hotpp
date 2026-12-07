#!/usr/bin/env python3
# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

"""Run the ctest suite of a preset in parallel.

Each GoogleTest case is its own ctest test (gtest_discover_tests), so ctest -j is the finest
split that exists. A gtest shard of one binary would only repeat the start of the binary.
The script adds what ctest does not do:
  - -j defaults to the number of cores;
  - ctest orders the long tests first when it has cost data (.cost file of a past run);
  - GUI tests run in Xvfb, off the user display;
  - a failed test runs again alone, so a timing test that failed under load shows as flaky;
  - --shard K/N runs each Nth test: use it to split the suite over N machines or jobs.

Example: python3 -I tools/run_tests.py linux-clang-files-dbg -R "Arith|Migrate"
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import time


def run(cmd, env, log):
    start = time.time()
    with open(log, "w") as f:
        rc = subprocess.call(cmd, env=env, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT)
    return rc, time.time() - start


def failed_names(log):
    text = open(log, errors="replace").read()
    m = re.search(r"The following tests FAILED:\n(.*?)\nErrors while running CTest", text, re.S)
    if not m:
        return []
    return [re.sub(r"^\s*\d+ - (.*?) \(.*\)$", r"\1", line) for line in m.group(1).splitlines() if line.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("preset", help="a ctest preset, for example linux-clang-files-dbg")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 8, help="parallel tests (default: cores)")
    ap.add_argument("-R", "--regex", help="run the tests that match this regex")
    ap.add_argument("-E", "--exclude", help="skip the tests that match this regex")
    ap.add_argument("--shard", metavar="K/N", help="run the tests K, K+N, K+2N ... (K counts from 1)")
    ap.add_argument("--log", default="test-run.log", help="the ctest output (default: test-run.log)")
    ap.add_argument("--no-retry", action="store_true", help="do not run the failed tests again alone")
    ap.add_argument("--no-xvfb", action="store_true", help="do not use xvfb-run")
    a = ap.parse_args()

    env = dict(os.environ)
    cmd = ["ctest", "--preset", a.preset, "-j", str(a.jobs), "--output-on-failure"]
    if a.regex:
        cmd += ["-R", a.regex]
    if a.exclude:
        cmd += ["-E", a.exclude]
    if a.shard:
        k, n = (int(x) for x in a.shard.split("/"))
        if not 1 <= k <= n:
            sys.exit("--shard K/N needs 1 <= K <= N")
        cmd += ["-I", "%d,,%d" % (k, n)]

    if not a.no_xvfb and sys.platform.startswith("linux") and shutil.which("xvfb-run"):
        # Wayland and SDL3 can ignore Xvfb when WAYLAND_DISPLAY is set.
        env.pop("WAYLAND_DISPLAY", None)
        env["SDL_VIDEODRIVER"] = "x11"
        cmd = ["xvfb-run", "-a"] + cmd

    rc, secs = run(cmd, env, a.log)
    print("ctest finished in %.0f s, exit code %d, log %s" % (secs, rc, a.log))
    names = failed_names(a.log) if rc else []
    if not names:
        return rc

    print("%d failed under load:" % len(names))
    for n in names:
        print("  " + n)
    if a.no_retry:
        return rc

    # Run each failed test alone: a pass here means that the test is flaky under load.
    still = []
    for n in names:
        one = [c for c in cmd[:cmd.index("ctest") + 1]] + ["--preset", a.preset, "-R", "^" + re.escape(n) + "$"]
        r, _ = run(one, env, a.log + ".retry")
        print("  retry %s: %s" % (n, "pass (flaky under load)" if r == 0 else "FAIL"))
        if r:
            still.append(n)
    if still:
        print("%d tests fail also alone." % len(still))
        return 1
    print("All failures passed alone. Treat them as load-sensitive.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
