"""Plot data.csv. Install the plotting dependency with: pip install matplotlib."""

import argparse
import csv
from datetime import datetime
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description="Plot DHT11 temperature and humidity.")
    parser.add_argument("csv_file", nargs="?", type=Path,
                        default=Path(__file__).with_name("lab5_ajb203_checkpoint3.csv"))
    parser.add_argument("--no-show", action="store_true",
                        help="Save the plot without opening a window.")
    args = parser.parse_args()

    readings = []
    with args.csv_file.open(newline="") as file:
        for row in csv.DictReader(file):
            readings.append((datetime.fromisoformat(row["timestamp"]),
                             float(row["temp"]), float(row["humidity"])))
    if not readings:
        parser.error("The CSV contains no readings.")
    readings.sort(key=lambda reading: reading[0])
    timestamps, temperatures, humidities = zip(*readings)

    import matplotlib
    if args.no_show:
        matplotlib.use("Agg")
    import matplotlib.dates as mdates
    import matplotlib.pyplot as plt

    fig, axes = plt.subplots(2, 1, figsize=(12, 7), sharex=True,
                             layout="constrained")
    axes[0].plot(timestamps, temperatures, color="tab:red", linewidth=1)
    axes[0].set_ylabel("Temperature (°F)")
    axes[0].set_title("DHT11 temperature and humidity")
    axes[1].plot(timestamps, humidities, color="tab:blue", linewidth=1)
    axes[1].set_ylabel("Relative humidity (%)")
    axes[1].set_xlabel("Time (as recorded in CSV)")
    for axis in axes:
        axis.grid(True, alpha=0.3)
    locator = mdates.AutoDateLocator()
    axes[1].xaxis.set_major_locator(locator)
    axes[1].xaxis.set_major_formatter(mdates.ConciseDateFormatter(locator))

    output = args.csv_file.with_name(args.csv_file.stem + "_plot.png")
    fig.savefig(output, dpi=200)
    print(f"Plotted {len(readings)} readings. Saved to {output}")
    if not args.no_show:
        plt.show()
    plt.close(fig)


if __name__ == "__main__":
    main()
