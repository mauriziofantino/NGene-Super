#!/usr/bin/env python3
"""Import recent IGS/BKG or DLR broadcast navigation into an NGene EVO profile."""

import argparse
from datetime import date, datetime, timedelta, timezone
import gzip
from io import BytesIO
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from email.utils import formatdate
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import urlparse
from urllib.request import Request, urlopen


WEEK = 604800
MAX_AGE = 7200
BKG_LATEST = "https://igs.bkg.bund.de/root_ftp/NTRIP/BRDC/brdc_last.rnx.Z"
MAX_INPUT = 32 * 1024 * 1024
EPOCHS = {
    "G": datetime(1980, 1, 6, tzinfo=timezone.utc),
    "E": datetime(1999, 8, 22, tzinfo=timezone.utc),
    "C": datetime(2006, 1, 1, tzinfo=timezone.utc),
}
BANKS = {"G": 0, "E": 1, "C": 2}
TYPES = {"G": "LNAV", "E": "INAV", "C": "CNV1"}


def values(line, start, count, optional=False):
    """Read the fixed-width E19 fields from RINEX navigation records."""
    fields = [line[start + 19*i:start + 19*(i+1)].strip() for i in range(count)]
    result = [float(field.replace("D", "E")) if field or not optional else None
              for field in fields]
    if any(value is not None and not math.isfinite(value) for value in result):
        raise ValueError("nonfinite RINEX field")
    return result


def epoch(line, start):
    pieces = list(map(int, line[start:23].split()))
    return datetime(*pieces, tzinfo=timezone.utc)


def utc(system, native_epoch, gps_utc):
    return native_epoch - timedelta(seconds=gps_utc - (14 if system == "C" else 0))


def records(text):
    """Yield marker and payload for supported RINEX 4 navigation records."""
    lines = iter(text.splitlines())
    version = next(lines, "")
    format_version = version[0:9].strip()
    if not format_version.startswith(("3.", "4.")) or version[20:21] != "N":
        raise ValueError("expected a RINEX 3 or 4 navigation file")
    if not any(line[60:].strip() == "END OF HEADER" for line in lines):
        raise ValueError("missing END OF HEADER")
    if format_version.startswith("3."):
        # RINEX 3 has no message identifiers. Only GPS LNAV and Galileo
        # I/NAV (validated via its data-source bits) are compatible here.
        marker = None
        payload = []
        for line in lines:
            if re.match(r"[A-Z][0-9]{2} ", line):
                if marker:
                    yield marker, payload
                system = line[0]
                marker = ["EPH", line[:3], TYPES[system]] if system in "GE" else None
                payload = []
            if marker:
                payload.append(line)
        if marker:
            yield marker, payload
        return
    marker = None
    payload = []
    for line in lines:
        if line.startswith(">"):
            if marker:
                yield marker, payload
            marker, payload = line[1:].split(), []
        elif marker:
            payload.append(line)
    if marker:
        yield marker, payload


def ephemeris(system, lines, gps_utc, as_of):
    """Map RINEX 4 LNAV, INAV and B1C CNV1 to the EVO broadcast model."""
    native = epoch(lines[0], 4)
    reference = utc(system, native, gps_utc)
    age = (as_of - reference).total_seconds()
    if not 0 <= age <= MAX_AGE:
        return None
    week, toc = divmod(int((native - EPOCHS[system]).total_seconds()), WEEK)
    rows = [values(line, 4, 4, optional=True) for line in lines[1:]]
    if system == "C":
        signal_type = rows[4][2]
        health, integrity, clock_issue = rows[7][1:]
        issue = rows[8][3]
        if (signal_type not in (2, 3) or health != 0 or integrity != 0 or issue is None or
                clock_issue is None or issue != (int(clock_issue) & 255)):
            return None
        axis_rate, motion_rate = rows[0][0], rows[4][1]
        isc, _, tgd, tgd_b2a = rows[6]
        bgd_a = bgd_b = 0.0
    else:
        issue = rows[0][0]
        health = rows[5][1]
        if health is None or int(health) != health:
            return None
        if system == "G":
            clock_issue, tgd = rows[5][3], rows[5][2]
            if (health != 0 or issue is None or clock_issue is None or
                    issue != (int(clock_issue) & 255)):
                return None
            bgd_a = bgd_b = 0.0
        else:
            sources = rows[4][1]
            # Require E1-B I/NAV and zero E1-B health/DVS bits.
            if sources is None or not int(sources) & 1 or int(health) & 7:
                return None
            clock_issue, tgd = issue, 0.0
            bgd_a, bgd_b = rows[5][2:]
        axis_rate = motion_rate = isc = tgd_b2a = 0.0
    _, crs, delta_n, anomaly = rows[0]
    cuc, eccentricity, cus, sqrt_a = rows[1]
    toe, cic, omega_0, cis = rows[2]
    inclination, crc, omega, omega_dot = rows[3]
    inclination_dot = rows[4][0]
    if toe is None or abs(math.remainder(toc + age - toe, WEEK)) > MAX_AGE:
        return None
    clock = values(lines[0], 23, 3)
    orbit_clock = [toe, toc, sqrt_a, eccentricity, anomaly, delta_n, omega_0, inclination,
                   omega, omega_dot, inclination_dot, cuc, cus, crc, crs, cic, cis,
                   axis_rate, motion_rate, *clock, tgd, bgd_a, bgd_b, isc, tgd_b2a, 0.0]
    if any(field is None for field in orbit_clock) or issue is None or clock_issue is None:
        return None
    return reference.timestamp(), toc, int(issue), int(clock_issue), week, orbit_clock


def ionosphere(system, message, lines, gps_utc, as_of):
    """Map RINEX 4 ION coefficients into Klobuchar, NeQuick-G or BDGIM."""
    reference = utc(system, epoch(lines[0], 4), gps_utc)
    if not 0 <= (as_of - reference).total_seconds() <= MAX_AGE:
        return None
    first = values(lines[0], 23, 3)
    if system == "G" and message in ("LNAV", "CNVX"):
        coefficients = first + values(lines[1], 4, 4) + values(lines[2], 4, 1) + [0.0] * 12
    elif system == "E" and message in ("IFNV", "INAV", "FNAV"):
        coefficients = [0.0] * 8 + first + [0.0] * 9
    elif system == "C" and message in ("CNVX", "CNV1", "CNV2", "CNV3"):
        coefficients = [0.0] * 11 + first + values(lines[1], 4, 4) + values(lines[2], 4, 2)
    else:
        return None
    return reference.timestamp(), coefficients


def newer_orbit(candidate, current):
    """Require both absolute epochs to be at least as new."""
    clock_difference = candidate[0] - current[0]
    orbit_difference = (clock_difference +
                        math.remainder(candidate[5][0] - candidate[1], WEEK) -
                        math.remainder(current[5][0] - current[1], WEEK))
    return min(clock_difference, orbit_difference) >= 0 and max(
        clock_difference, orbit_difference) > 0


def convert(text, as_of, gps_utc):
    """Select the most recent usable records available by the requested UTC instant."""
    ephemerides = {}
    models = {}
    for marker, lines in records(text):
        if len(marker) < 3 or not lines:
            continue
        category, satellite, message = marker[:3]
        system = satellite[:1]
        if system not in BANKS:
            continue
        try:
            if category == "EPH" and TYPES[system] == message and lines[0][:3] == satellite:
                prn = int(satellite[1:])
                if not 1 <= prn <= {"G": 32, "E": 36, "C": 63}[system]:
                    continue
                converted = ephemeris(system, lines, gps_utc, as_of)
                if converted and (satellite not in ephemerides or
                                  newer_orbit(converted, ephemerides[satellite])):
                    ephemerides[satellite] = converted
            elif category == "ION":
                converted = ionosphere(system, message, lines, gps_utc, as_of)
                if converted and (satellite not in models or converted[0] > models[satellite][0]):
                    models[satellite] = converted
        except (ValueError, IndexError, TypeError):
            continue
    fallback = {}
    for satellite, model in models.items():
        system = satellite[0]
        if system not in fallback or model[0] > fallback[system][0]:
            fallback[system] = model
    for satellite, fields in sorted(ephemerides.items()):
        system = satellite[0]
        reference, toc, issue, clock_issue, week, orbit_clock = fields
        model_time, coefficients = models.get(
            satellite, fallback.get(system, (0, [0.0] * 20)))
        leap = gps_utc - (14 if system == "C" else 0)
        prefix = f"E {BANKS[system]} {int(satellite[1:])} {reference:.0f} {toc} "
        yield (prefix + f"{issue} {clock_issue} {week} 0 {model_time:.0f} {leap} " +
               " ".join(f"{value:.17g}" for value in orbit_clock + coefficients))


def contents(source, headers=None):
    """Read a bounded local RINEX file or HTTPS response, including gzip."""
    if isinstance(source, Path):
        with source.open("rb") as stream:
            data = stream.read(MAX_INPUT + 1)
    else:
        if urlparse(source).scheme != "https":
            raise ValueError("the import URL must use HTTPS")
        with urlopen(Request(source, headers=headers or {}), timeout=8) as stream:
            if urlparse(stream.geturl()).scheme != "https":
                raise ValueError("the import URL redirected away from HTTPS")
            data = stream.read(MAX_INPUT + 1)
    return decode_contents(data)


def decode_contents(data):
    """Expand a bounded RINEX product and decode its ASCII representation."""
    if len(data) > MAX_INPUT:
        raise ValueError("navigation file exceeds the import limit")
    if data.startswith(b"\x1f\x9d"):
        data = uncompress(data)
    if data.startswith(b"\x1f\x8b"):
        with gzip.GzipFile(fileobj=BytesIO(data)) as stream:
            data = stream.read(MAX_INPUT + 1)
    if len(data) > MAX_INPUT:
        raise ValueError("navigation file exceeds the import limit")
    return data.decode("ascii")


def uncompress(data):
    """Expand the public BKG Unix-compress product with gzip or 7-Zip."""
    gzip_executable = shutil.which("gzip")
    seven_zip = shutil.which("7z")
    if os.name == "nt" and not gzip_executable:
        git = shutil.which("git")
        if git:
            candidate = Path(git).resolve().parent.parent / "usr/bin/gzip.exe"
            if candidate.is_file():
                gzip_executable = str(candidate)
    if os.name == "nt" and not seven_zip:
        candidate = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "7-Zip/7z.exe"
        if candidate.is_file():
            seven_zip = str(candidate)
    if not gzip_executable and not seven_zip:
        raise ValueError("gzip or 7-Zip is required to read the BKG .Z product")
    with tempfile.TemporaryDirectory() as work:
        archive = Path(work) / "broadcast.rnx.Z"
        archive.write_bytes(data)
        command = ([gzip_executable, "-dc", str(archive)] if gzip_executable else
                   [seven_zip, "e", "-so", str(archive)])
        with subprocess.Popen(command, stdout=subprocess.PIPE) as process:
            unpacked = process.stdout.read(MAX_INPUT + 1)
            if len(unpacked) > MAX_INPUT:
                process.kill()
                raise ValueError("expanded navigation file exceeds the import limit")
            if process.wait() != 0:
                raise ValueError("cannot expand Unix-compress navigation data")
    return unpacked


def merge_import(previous, incoming, as_of):
    """Keep fresh independent orbit/clock and ionosphere winners on disk."""
    orbits = {}
    models = {}
    now = as_of.timestamp()
    for line in (*previous, *incoming):
        fields = line.split()
        if len(fields) != 59 or fields[0] not in ("E", "I"):
            continue
        try:
            bank, prn = map(int, fields[1:3])
            if not 0 <= bank <= 2 or not 1 <= prn <= (32, 36, 63)[bank]:
                continue
            key = bank, prn
            model_time = float(fields[9])
            if 0 <= now - model_time <= MAX_AGE and (
                    key not in models or model_time > float(models[key][9])):
                models[key] = fields
            if fields[0] != "E":
                continue
            reference, tow = map(float, fields[3:5])
            toe, toc = map(float, fields[11:13])
            age = now - reference
            if (not 0 <= age <= MAX_AGE or
                    abs(math.remainder(tow + age - toe, WEEK)) > MAX_AGE or
                    abs(math.remainder(tow + age - toc, WEEK)) > MAX_AGE):
                continue
            epochs = (reference + math.remainder(toe - tow, WEEK),
                      reference + math.remainder(toc - tow, WEEK))
            if key not in orbits or all(
                    new >= old for new, old in zip(epochs, orbits[key][1])):
                if key not in orbits or epochs != orbits[key][1]:
                    orbits[key] = (fields, epochs)
        except (ValueError, OverflowError):
            continue
    merged = []
    for key in sorted(orbits.keys() | models.keys()):
        if key in orbits:
            fields = orbits[key][0].copy()
            fields[9] = "0"
            fields[39:] = ["0"] * 20
        else:
            fields = models[key].copy()
            fields[0] = "I"
        if key in models:
            model = models[key]
            fields[9:11] = model[9:11]
            fields[39:] = model[39:]
        merged.append(" ".join(fields))
    return merged


def read_import(path):
    if not path.is_file():
        return []
    with path.open(encoding="ascii") as stream:
        lines = stream.read(1024 * 1024 + 1)
    if len(lines) > 1024 * 1024:
        raise ValueError("normalized navigation import exceeds its size limit")
    header, _, records = lines.partition("\n")
    return records.splitlines() if header == "NGNAV1" else []


def bkg_day(day):
    year = day.year
    day_of_year = day.timetuple().tm_yday
    return (f"https://igs.bkg.bund.de/root_ftp/IGS/BRDC/{year}/{day_of_year:03}/"
            f"BRD400DLR_S_{year}{day_of_year:03}0000_01D_MN.rnx.gz")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True, type=Path, help="EVO profile directory")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--file", type=Path, help="RINEX 4 navigation file, optionally gzipped")
    source.add_argument("--url", help="HTTPS RINEX 4 navigation file")
    source.add_argument("--bkg-live", action="store_true", help="refresh from the IGS/BKG live feed")
    source.add_argument("--bkg-day", type=date.fromisoformat, help="DLR daily archive date YYYY-MM-DD")
    source.add_argument("--providers", action="store_true", help="run the live A-GNSS provider manager")
    parser.add_argument("--once", action="store_true", help="run one cycle with --providers")
    parser.add_argument("--navigation-only", action="store_true", help="use only RINEX providers")
    parser.add_argument("--at", type=datetime.fromisoformat, help="UTC time of use; default now")
    parser.add_argument("--gps-utc", type=int, default=18, help="GPST minus UTC at the import epoch")
    args = parser.parse_args()
    if (args.once or args.navigation_only) and not args.providers:
        parser.error("--once and --navigation-only require --providers")
    if args.providers:
        # The C launcher selects isolated Python mode. Load only sibling EVO modules.
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import gnss_assistance_providers
        args.profile.mkdir(exist_ok=True)
        gnss_assistance_providers.serve(args.profile, sys.modules[__name__], args.once,
                                        args.navigation_only)
        return
    as_of = args.at or datetime.now(timezone.utc)
    if as_of.tzinfo is None or not 14 <= args.gps_utc <= 60:
        parser.error("--at requires a timezone and --gps-utc must be in [14, 60]")
    try:
        args.profile.mkdir(exist_ok=True)
        destination = args.profile / "navigation-import.txt"
        previous = read_import(destination)
        if args.bkg_live:
            headers = {}
            retained = merge_import([], previous, as_of)
            if destination.is_file() and any(line.startswith("E ") for line in retained):
                headers["If-Modified-Since"] = formatdate(destination.stat().st_mtime, usegmt=True)
            incoming = []
            try:
                incoming = list(convert(contents(BKG_LATEST, headers),
                                        as_of, args.gps_utc))
            except HTTPError as error:
                if error.code != 304:
                    print(f"Navigation import: BKG live: {error}", file=sys.stderr)
            except (OSError, ValueError) as error:
                print(f"Navigation import: BKG live: {error}", file=sys.stderr)
            for day in sorted({as_of.date(), (as_of - timedelta(seconds=MAX_AGE)).date()}):
                try:
                    incoming.extend(convert(contents(bkg_day(day), headers), as_of, args.gps_utc))
                except HTTPError as error:
                    if error.code not in (304, 404):
                        print(f"Navigation import: BKG daily: {error}", file=sys.stderr)
                except (OSError, ValueError) as error:
                    print(f"Navigation import: BKG daily: {error}", file=sys.stderr)
            lines = merge_import(previous, incoming, as_of)
            if not incoming:
                if any(line.startswith("E ") for line in lines):
                    print("Navigation import: retained existing current data")
                    return
                raise ValueError("no healthy supported BKG ephemerides within two hours")
        else:
            url = bkg_day(args.bkg_day) if args.bkg_day else args.url
            incoming = list(convert(contents(args.file or url),
                                    as_of, args.gps_utc))
            if not incoming:
                raise ValueError("no healthy supported ephemerides within two hours of --at")
            lines = merge_import(previous, incoming, as_of)
        if lines == previous:
            return
        with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", dir=args.profile,
                                         prefix=".navigation-import-", suffix=".tmp",
                                         delete=False) as stream:
            temporary = Path(stream.name)
            try:
                stream.write("NGNAV1\n" + "\n".join(lines) + "\n")
                stream.close()
                os.replace(temporary, destination)
            finally:
                temporary.unlink(missing_ok=True)
        counts = [sum(line.startswith(f"E {bank} ") for line in lines) for bank in range(3)]
        print(f"Imported GPS {counts[0]}, Galileo {counts[1]}, BeiDou {counts[2]}")
    except (OSError, ValueError) as error:
        parser.exit(1, f"Navigation import: {error}\n")


if __name__ == "__main__":
    main()
