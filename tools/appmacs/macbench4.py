#!/usr/bin/env python3
"""Compare repeated MacBench 4.0 runs with the original Quadra results."""
import argparse
import math
from pathlib import Path
from statistics import median


TESTS = ("Processor", "Floating Point")
MODELS = ("Quadra 900", "Quadra 630")


def score(text):
    try:
        value = float(text)
    except ValueError:
        value = 0
    if not math.isfinite(value) or value <= 0:
        raise ValueError(f"expected a positive score, got {text!r}")
    return value


def read_result(path, model=None):
    # Original Results use MacRoman, tabs and CR. Allow UTF-8 exports too.
    raw = path.read_bytes()
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError:
        text = raw.decode("mac_roman")
    rows = [line.split("\t") for line in text.splitlines()]

    def field(name):
        matches = [row[1:] for row in rows if row[0].strip() == name + ":"]
        if len(matches) != 1:
            raise ValueError(f"{path}: expected one {name} row, found {len(matches)}")
        return [s.strip() for s in matches[0]]

    version = field("MacBench Version")
    if version not in (["MacBench® 4.0"], ["MacBench 4.0"]):
        raise ValueError(f"{path}: expected MacBench 4.0, got {' '.join(version)!r}")
    if model and field("Model") != ["Macintosh " + model]:
        raise ValueError(f"{path}: expected the bundled {model} result")
    result = []
    for test in TESTS:
        row = field(test)
        if len(row) != 2 or row[1] != "score":
            raise ValueError(f"{path}: missing {test} score")
        try:
            result.append(score(row[0]))
        except ValueError as error:
            raise ValueError(f"{path}: {test}: {error}") from error
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--references", required=True, type=Path, metavar="DIR",
                        help="MacBench 4.0 Results folder containing Quadra 900 and Quadra 630")
    parser.add_argument("files", nargs="*", type=Path, help="saved Results files for one configuration")
    parser.add_argument("--scores", nargs=2, action="append", default=[], metavar=("CPU", "FPU"),
                        help="one pair of displayed MacBench 4.0 scores, repeat for more runs")
    args = parser.parse_intermixed_args()
    if not args.files and not args.scores:
        parser.error("provide a Results file or --scores CPU FPU")
    try:
        refs = [read_result(args.references / name, name) for name in MODELS]
        runs = [read_result(path) for path in args.files]
        runs.extend([score(cpu), score(fpu)] for cpu, fpu in args.scores)
    except (OSError, ValueError) as error:
        parser.error(str(error))

    print(f"MacBench 4.0, n={len(runs)}. Percentages compare each median to the reference score.")
    print(f"{'Test':<16}{'Median':>8}{'Min':>8}{'Max':>8}" + "".join(f"{m:>18}" for m in MODELS))
    for i, test in enumerate(TESTS):
        samples = [run[i] for run in runs]
        mid = median(samples)
        ratios = [f"{mid / ref[i]:.1%} of {ref[i]:g}" for ref in refs]
        print(f"{test:<16}{mid:8g}{min(samples):8g}{max(samples):8g}" + "".join(f"{r:>18}" for r in ratios))


if __name__ == "__main__":
    main()
