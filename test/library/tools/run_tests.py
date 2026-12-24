"""Runs the parts of library-tests.exe side by side against the fake processors.

    python -I run_tests.py <library-tests.exe>      exit code 1 if any part failed
"""

import os
import subprocess
import sys
import time

PARTS = ["offline", "healthy", "faults"]
TIMEOUT_S = 90


def main():
    fake_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fake_logix.py")
    fake = subprocess.Popen([sys.executable, "-I", fake_path, str(TIMEOUT_S + 10)])
    time.sleep(1)
    failed = False
    try:
        if fake.poll() is not None:
            print("the fake processors did not start")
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
        fake.kill()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
