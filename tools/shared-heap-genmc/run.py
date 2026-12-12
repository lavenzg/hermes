#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.

"""Run with python3 tools/shared-heap-genmc/run.py --genmc /path/to/genmc.

Build GenMC at fab5bba7d9efaf76990227c2f59d62c11c7ea2a3 with LLVM 19.
The checker compiles these small workloads directly, independently of CMake.
The two root models include Hermes' production SharedRootBarrier. Slot loads
and stores, allocation, key removal and collector work are modeled explicitly.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
INCLUDE = HERE.parents[1] / "include"
# Name, source, defines, mutators, cycles, expected failing assertion.
CASES = (
    ("existing", "roots", [], 2, 1, None),
    ("newborn", "roots", ["BLACK"], 2, 1, None),
    ("detach", "roots", ["THIRD"], 3, 1, None),
    ("reuse", "reuse", [], 2, 2, None),
    ("stamped-reuse", "reuse", ["STAMPED"], 2, 2, None),
    ("publish", "publication", [], 1, 1, None),
    ("omit-pending", "roots", ["OMIT"], 2, 1, "marked[Y]"),
    ("split-acquire", "roots", ["SPLIT"], 2, 1, "marked[Y]"),
    ("skip-child", "roots", ["SKIP_CHILD"], 2, 1, "marked[Z]"),
    (
        "stale-guess", "reuse", ["STAMPED", "STALE_GUESS"], 2, 2,
        "static_cast<int>(observed >> 32) == expected",
    ),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--genmc", default="genmc")
    parser.add_argument("--timeout", type=int, default=120, help="seconds per case")
    parser.add_argument("--logs", type=Path, help="save full output and error traces")
    args = parser.parse_args()
    if args.logs:
        args.logs.mkdir(parents=True, exist_ok=True)
    version = subprocess.check_output([args.genmc, "--version"], text=True)
    print(version.strip(), flush=True)
    if "fab5bba" not in version:
        print("Use the pinned GenMC revision for reproducible results.", file=sys.stderr)
        return 2
    failed = False
    for model in ("rc11", "imm"):
        for name, src, flags, mutators, cycles, expected in CASES:
            cmd = [
                args.genmc,
                "--" + model,
                "--disable-estimation",
                "--disable-mm-detector",
                "--print-error-trace",
                "--",
                "-std=c++17",
                "-I" + str(INCLUDE),
                *["-D" + define + "=1" for define in flags],
                str(HERE / (src + ".cpp")),
            ]
            label = f"{model} {name} mutators={mutators} cycles={cycles}"
            try:
                result = subprocess.run(
                    cmd, text=True, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, timeout=args.timeout
                )
            except subprocess.TimeoutExpired:
                print(label, "INCOMPLETE (timeout)")
                failed = True
                continue
            output = result.stdout
            if args.logs:
                (args.logs / f"{model}-{name}.log").write_text(output)
            count = re.search(r"Number of complete executions explored: (\d+)", output)
            assertion = re.search(r"Assertion violation: (.*)", output)
            if expected:
                ok = (
                    result.returncode == 42
                    and assertion
                    and expected == assertion[1].strip()
                )
                status = "expected counterexample (stopped on assertion)"
            else:
                ok = (
                    result.returncode == 0
                    and "*** Verification complete." in output
                    and "No errors were detected." in output
                    and count and int(count[1]) > 0
                    and not assertion
                )
                status = "complete"
            print(label, "executions=" + (count[1] if count else "?"),
                  status if ok else "FAILED", flush=True)
            if not ok:
                print(output, file=sys.stderr)
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
