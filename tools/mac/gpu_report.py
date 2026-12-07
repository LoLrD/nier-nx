import re
import sys

REPORT = re.compile(r"\[\d{4}-\d\d-\d\d (\d\d:\d\d:\d\d)\.\d+\].*\[renut\] ([\d.]+) s: (\d+) game frames .*?GPU ([\d.]+) ms a frame \((\d+) frames\)")


def main(path: str) -> None:
    print(f"{'time':<9} {'fps':>6} {'GPU ms':>7}")
    with open(path, errors="replace") as log:
        for line in log:
            if m := REPORT.search(line):
                span, frames, gpu = float(m.group(2)), int(m.group(3)), float(m.group(4))
                print(f"{m.group(1):<9} {frames / span if span else 0.0:6.1f} {gpu:7.1f}")


if __name__ == "__main__":
    main(sys.argv[1])
