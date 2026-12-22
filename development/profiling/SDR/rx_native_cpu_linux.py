"""Run randomized native RX trials with OS CPU accounting on Linux."""
import argparse
import json
import os
from pathlib import Path
import random
import re
import subprocess
import time


def host_ticks():
    return [int(value) for value in Path("/proc/stat").read_text().splitlines()[0].split()[1:]]


def trial(binary, source, rate, seconds, directory):
    directory.mkdir()
    bandwidth = {4092000: 3500000, 8183800: 8000000, 16000000: 15000000}.get(rate, 0)
    profile = directory / "rx.ini"
    profile.write_text(f"""[frontend]
type={source}
sample_rate_hz={rate}
center_frequency_hz=1575381500
signal_frequency_hz=1575420000
[hackrf]
bandwidth_hz={bandwidth}
lna_gain_db=16
vga_gain_db=20
rf_amp=false
antenna_power=false
[rtlsdr]
auto_gain=false
gain_tenths_db=215
if_gain_db=45
bias_tee=false
[receiver]
mode=capture
run_seconds={seconds}
[buffer]
window_samples=16384
ingress_blocks=128
ring_blocks=16
overflow_policy=stop
[recording]
enabled=false
""")
    before = host_ticks()
    start = time.monotonic()
    with (directory / "stdout.log").open("w") as log:
        process = subprocess.Popen([binary, "--config", profile],
                                   stdout=log, stderr=subprocess.STDOUT)
        _, status, usage = os.wait4(process.pid, 0)
        process.returncode = os.waitstatus_to_exitcode(status)
    elapsed = time.monotonic() - start
    delta = [end - begin for begin, end in zip(before, host_ticks())]
    ticks = os.sysconf("SC_CLK_TCK")
    # Guest user time is already counted in user and nice. It is zero on this host.
    external_user = max(0, sum(delta[:2]) / ticks - usage.ru_utime) / elapsed
    log = (directory / "stdout.log").read_text()
    counters = {key: float(value) if "." in value else int(value)
                for key, value in re.findall(r"([a-z_]+)=(-?\d+(?:\.\d+)?)", log)}
    pairs = counters.get("pairs", 0)
    wall = counters.get("wall_s", 0)
    actual_rate = counters.get("actual_rate", 0)
    measured_cpu = counters.get("cpu_s", -1)
    valid = (process.returncode == 0 and wall >= seconds and actual_rate > 0
             and measured_cpu > 0 and abs(pairs / (wall * actual_rate) - 1) < .02
             and all(counters.get(key) == 0 for key in
                     ("gaps", "known_input_drops", "transport_errors")))
    result = dict(backend=str(binary), source=source, requested_rate=rate, valid=valid,
                  exit=process.returncode, elapsed_s=elapsed, external_user_cores=external_user,
                  host_ticks=delta, involuntary_switches=usage.ru_nivcsw, **counters)
    result["cpu_ms_per_mpair"] = 1e9 * measured_cpu / pairs if valid else None
    result["external_load_flag"] = external_user > .25
    (directory / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(directory.name, json.dumps(result), flush=True)
    time.sleep(.25)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--direct", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=10)
    parser.add_argument("--seconds", type=int, default=5)
    parser.add_argument("--rates", choices=("all", "smoke"), default="all")
    args = parser.parse_args()
    args.output.mkdir()
    sdk, direct = (item.resolve(strict=True) for item in (args.sdk, args.direct))
    hackrf_rates = (4092000, 8183800, 16000000) if args.rates == "all" else (16000000,)
    rtl_rates = (1024000, 2048000, 2400000) if args.rates == "all" else (1024000,)
    results = []
    randomizer = random.Random(1838)
    # Adjacent A/B pairs see similar host conditions. Each rate gets five runs in each order.
    order = {rate: [False, True] * (args.rounds // 2) + [False] * (args.rounds % 2)
             for rate in hackrf_rates}
    for directions in order.values():
        randomizer.shuffle(directions)
    for index in range(args.rounds):
        combinations = [("hackrf", rate) for rate in hackrf_rates]
        combinations += [("rtlsdr", rate) for rate in rtl_rates]
        randomizer.shuffle(combinations)
        for source, rate in combinations:
            backends = [("sdk", sdk)]
            if source == "hackrf":
                backends.append(("direct", direct))
                if order[rate][index]:
                    backends.reverse()
            for label, binary in backends:
                directory = args.output / f"r{index + 1:02d}-{source}-{rate}-{label}"
                result = trial(binary, source, rate, args.seconds, directory)
                results.append(dict(result, round=index + 1, label=label))
                (args.output / "results.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
