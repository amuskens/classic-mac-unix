#!/usr/bin/env python3
"""Compare repeated MacBench runs with benchmarks from the same release."""
import argparse
import math
from pathlib import Path
from statistics import median


TESTS = ("Processor", "Floating Point")
MODELS = ("Quadra 900", "Quadra 630")
MODELS_2 = ("LC", "IIci", "LC III", "LC 475", "Quadra 610")
RELEASES = {
    "4.0": ("MacBench® 4.0", "MacBench 4.0"),
    "2.0": ("MacBench™ v2.0", "MacBench v2.0"),
}


def score(text):
    try:
        value = float(text)
    except ValueError:
        value = 0
    if not math.isfinite(value) or value <= 0:
        raise ValueError(f"expected a positive score, got {text!r}")
    return value


def read_result(path, model=None, release="4.0"):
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
    if len(version) != 1 or version[0] not in RELEASES[release]:
        raise ValueError(f"{path}: expected MacBench {release}, got {' '.join(version)!r}")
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
    parser.add_argument("--release", choices=RELEASES, default="4.0",
                        help="version used for every file and score (default 4.0)")
    parser.add_argument("--references", required=True, type=Path, metavar="DIR",
                        help="original Results folder for the selected version")
    parser.add_argument("files", nargs="*", type=Path, help="saved Results files for one configuration")
    parser.add_argument("--scores", nargs=2, action="append", default=[], metavar=("CPU", "FPU"),
                        help="one pair of displayed scores, repeat for more runs")
    args = parser.parse_intermixed_args()
    if not args.files and not args.scores:
        parser.error("provide a Results file or --scores CPU FPU")
    try:
        models = MODELS_2 if args.release == "2.0" else MODELS
        refs = [read_result(args.references / name, name, args.release) for name in models]
        runs = [read_result(path, release=args.release) for path in args.files]
        runs.extend([score(cpu), score(fpu)] for cpu, fpu in args.scores)
    except (OSError, ValueError) as error:
        parser.error(str(error))

    print(f"MacBench {args.release}, n={len(runs)}. Percentages compare each median to the reference score.")
    print(f"{'Test':<16}{'Median':>8}{'Min':>8}{'Max':>8}" + "".join(f"{m:>18}" for m in models))
    for i, test in enumerate(TESTS):
        samples = [run[i] for run in runs]
        mid = median(samples)
        ratios = [f"{mid / ref[i]:.1%} of {ref[i]:g}" for ref in refs]
        print(f"{test:<16}{mid:8g}{min(samples):8g}{max(samples):8g}" + "".join(f"{r:>18}" for r in ratios))


if __name__ == "__main__":
    main()
