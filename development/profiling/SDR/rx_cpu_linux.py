"""Measure Linux EVO RX CPU time and continuity with the isolated RX probe."""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import time


def measure(binary, source, rate, seconds, directory, rtl_gain, rtl_if_gain):
    directory.mkdir()
    bandwidth = 0
    if source == "hackrf":
        bandwidth = 8000000 if rate == 8183800 else 15000000
    tuning = 1575381500 if rate == 8183800 else 1575420000
    profile = directory / "rx.ini"
    profile.write_text(f"""[frontend]
type={source}
sample_rate_hz={rate}
center_frequency_hz={tuning}
signal_frequency_hz=1575420000
[hackrf]
bandwidth_hz={bandwidth}
lna_gain_db=16
vga_gain_db=20
rf_amp=false
antenna_power=false
[rtlsdr]
auto_gain=false
gain_tenths_db={rtl_gain}
if_gain_db={rtl_if_gain}
bias_tee=false
[receiver]
mode=capture
run_seconds={seconds}
[buffer]
window_samples={(rate + 500) // 1000}
ingress_blocks=128
ring_blocks=16
overflow_policy=stop
[recording]
enabled=false
[analysis]
spectrum_enabled=false
histogram_enabled=false
[acquisition]
enabled=false
[galileo_acquisition]
enabled=false
[beidou_acquisition]
enabled=false
""")
    start = time.monotonic()
    with (directory / "stdout.log").open("w") as log:
        process = subprocess.Popen(
            [binary, "--config", profile],
            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
        )
        _, status, usage = os.wait4(process.pid, 0)
        process.returncode = os.waitstatus_to_exitcode(status)
    wall = time.monotonic() - start
    log_text = (directory / "stdout.log").read_text()
    counters = {name: int(value) for name, value in re.findall(
        r"(processed_pairs|written_pairs|gaps|known_input_drops|queued_discarded_at_stop|received_pairs|transport_errors|first_transfer_pairs|native_peak|common_peak)=(\d+)",
        log_text)}
    pair_count = counters.get("processed_pairs", 0)
    cpu = usage.ru_utime + usage.ru_stime
    result = {
        "backend": binary, "source": source, "sample_rate_hz": rate,
        "duration_s": seconds, "elapsed_s": wall, "user_cpu_s": usage.ru_utime,
        "system_cpu_s": usage.ru_stime, "cpu_s": cpu,
        "cpu_ms_per_mpair": 1e9 * cpu / pair_count if pair_count else None,
        "exit": process.returncode, "directory": str(directory), **counters,
    }
    result["valid"] = (process.returncode == 0 and
                       abs(pair_count / (seconds * rate) - 1) < 0.01 and
                       counters.get("gaps") == counters.get("known_input_drops") ==
                       counters.get("written_pairs") == counters.get("transport_errors") == 0)
    (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result), flush=True)
    time.sleep(1)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", choices=("hackrf", "rtlsdr"), required=True)
    parser.add_argument("--rate", type=int, required=True)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--rtl-gain-tenths-db", type=int, default=215)
    parser.add_argument("--rtl-if-gain-db", type=int, default=45)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("binaries", nargs="+", type=Path)
    args = parser.parse_args()
    binaries = [str(path.resolve(strict=True)) for path in args.binaries]
    args.output.mkdir()
    results = []
    for trial in range(args.rounds):
        order = binaries if trial % 2 == 0 else list(reversed(binaries))
        for index, binary in enumerate(order):
            results.append(measure(binary, args.source, args.rate, args.seconds,
                                   args.output / f"r{trial + 1}-{index + 1}",
                                   args.rtl_gain_tenths_db, args.rtl_if_gain_db))
    summary = {}
    for binary in binaries:
        selected = [r for r in results if r["backend"] == binary]
        values = [r["cpu_ms_per_mpair"] for r in selected if r["valid"]]
        summary[binary] = {
            "valid_runs": len(values), "attempted_runs": len(selected),
            "median_cpu_ms_per_mpair": statistics.median(values) if values else None,
            "range_cpu_ms_per_mpair": [min(values), max(values)] if values else None,
        }
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary), flush=True)


if __name__ == "__main__":
    main()
