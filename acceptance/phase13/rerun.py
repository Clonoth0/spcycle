"""Reuse the original 12-injection native harness and write this release's results separately."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "phase10"))
import rerun as native_harness

if __name__ == "__main__":
    native_harness.HERE = HERE
    native_harness.main()

