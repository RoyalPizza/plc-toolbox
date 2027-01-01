"""Runs the parts of library-tests.exe side by side against the virtual PLCs.

    python -I run_tests.py <library-tests.exe> <library-sim.exe>      exit code 1 if any part failed
"""

import subprocess
import sys
import time

PARTS = ["offline", "healthy", "faults", "live", "answers"]
TIMEOUT_S = 90


def main():
    sim = subprocess.Popen([sys.argv[2], str(TIMEOUT_S + 10)])
    time.sleep(1)
    failed = False
    try:
        if sim.poll() is not None:
            print("the virtual PLCs did not start")
            return 1
        tests = [
            subprocess.Popen(
                [sys.argv[1], part], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True
            )
            for part in PARTS
        ]
        for part, test in zip(PARTS, tests):
            output, _ = test.communicate(timeout=TIMEOUT_S)
            print(f"--- {part}\n{output}", end="")
            failed = failed or test.returncode != 0
    finally:
        sim.kill()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
