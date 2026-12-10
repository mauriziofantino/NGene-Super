"""Bounded RTCM 3 decoder for broadcast ephemerides and station diagnostics."""

from datetime import timedelta
import math

WEEK_SECONDS = 604800
METRES_PER_LIGHT_MILLISECOND = 299792.458
MSM_SYSTEMS = {107: "GPS", 108: "GLONASS", 109: "Galileo", 110: "SBAS",
               111: "QZSS", 112: "BeiDou", 113: "NavIC"}
EPHEMERIS_MESSAGES = frozenset((1019, 1046))


def crc24q(data):
    """RTCM CRC-24Q, initial state zero and no final XOR."""
    crc = 0
    for byte in data:
        crc ^= byte << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc


class Frames:
    def __init__(self):
        self.pending = bytearray()
        self.bad_crc = 0

    def feed(self, chunk):
        self.pending.extend(chunk)
        while self.pending:
            preamble = self.pending.find(b"\xd3")
            if preamble < 0:
                self.pending.clear()
                break
            del self.pending[:preamble]
            if len(self.pending) < 3:
                break
            if self.pending[1] & 0xFC:
                del self.pending[0]
                continue
            size = ((self.pending[1] & 3) << 8) | self.pending[2]
            end = 3 + size
            if len(self.pending) < end + 3:
                break
            if crc24q(self.pending[:end]) != int.from_bytes(self.pending[end:end + 3], "big"):
                self.bad_crc += 1
                del self.pending[0]
                continue
            payload = bytes(self.pending[3:end])
            del self.pending[:end + 3]
            if size >= 2:
                yield payload


class Bits:
    def __init__(self, data):
        self.value = int.from_bytes(data, "big")
        self.remaining = 8 * len(data)

    def unsigned(self, count):
        self.remaining -= count
        if self.remaining < 0:
            raise ValueError("truncated RTCM payload")
        return (self.value >> self.remaining) & ((1 << count) - 1)

    def signed(self, count):
        value = self.unsigned(count)
        sign = 1 << (count - 1)
        return (value ^ sign) - sign

    def binary(self, count, exponent, signed=True):
        raw = self.signed(count) if signed else self.unsigned(count)
        return math.ldexp(raw, exponent)


def ephemeris(message, bits, as_of, gps_utc, orbit_epochs, max_age):
    """Decode GPS LNAV and Galileo E1 I/NAV into the receiver's broadcast schema."""
    gps = message == 1019
    system = "G" if gps else "E"
    prn = bits.unsigned(6)
    week_bits = 10 if gps else 12
    week = bits.unsigned(week_bits)
    if not 1 <= prn <= (32 if gps else 36):
        return None
    issue = None if gps else bits.unsigned(10)
    accuracy = bits.unsigned(4 if gps else 8)
    if gps:
        bits.unsigned(2)  # L2 codes
    inclination_rate = bits.binary(14, -43) * math.pi
    if gps:
        issue = bits.unsigned(8)
    epoch_bits = 16 if gps else 14
    epoch_scale = 16 if gps else 60
    toc = bits.unsigned(epoch_bits) * epoch_scale
    af2 = bits.binary(8, -55) if gps else bits.binary(6, -59)
    af1 = bits.binary(16, -43) if gps else bits.binary(21, -46)
    af0 = bits.binary(22, -31) if gps else bits.binary(31, -34)
    clock_issue = bits.unsigned(10) if gps else issue

    crs = bits.binary(16, -5)
    delta_n = bits.binary(16, -43) * math.pi
    anomaly = bits.binary(32, -31) * math.pi
    cuc = bits.binary(16, -29)
    eccentricity = bits.binary(32, -33, signed=False)
    cus = bits.binary(16, -29)
    sqrt_a = bits.binary(32, -19, signed=False)
    toe = bits.unsigned(epoch_bits) * epoch_scale
    cic = bits.binary(16, -29)
    longitude = bits.binary(32, -31) * math.pi
    cis = bits.binary(16, -29)
    inclination = bits.binary(32, -31) * math.pi
    crc = bits.binary(16, -5)
    perigee = bits.binary(32, -31) * math.pi
    longitude_rate = bits.binary(24, -43) * math.pi
    if gps:
        tgd = bits.binary(8, -31)
        health = bits.unsigned(6)
        bits.unsigned(2)  # L2 P flag and fit interval
        bgd_a = bgd_b = 0
        if health or accuracy == 15 or issue != clock_issue & 255:
            return None
    else:
        tgd = 0
        bgd_a = bits.binary(10, -32)
        bgd_b = bits.binary(10, -32)
        bits.unsigned(3)  # E5b health and data validity
        if bits.unsigned(3) or accuracy == 255:
            return None
        bits.unsigned(2)  # Reserved bits
    if bits.remaining >= 8 or not (4000 <= sqrt_a <= 7000 and 0 <= eccentricity < 1 and
                                   toc < WEEK_SECONDS and toe < WEEK_SECONDS):
        return None

    epoch = orbit_epochs[system]
    native = as_of + timedelta(seconds=gps_utc)
    current_week = int((native - epoch).total_seconds() // WEEK_SECONDS)
    modulus = 1 << week_bits
    week += modulus * ((current_week - week + modulus // 2) // modulus)
    reference = epoch + timedelta(seconds=week * WEEK_SECONDS + toc - gps_utc)
    age = (as_of - reference).total_seconds()
    if not 0 <= age <= max_age or abs(math.remainder(toc + age - toe, WEEK_SECONDS)) > max_age:
        return None
    values = (toe, toc, sqrt_a, eccentricity, anomaly, delta_n, longitude, inclination,
              perigee, longitude_rate, inclination_rate, cuc, cus, crc, crs, cic, cis, 0, 0,
              af0, af1, af2, tgd, bgd_a, bgd_b, 0, 0, 0, *([0] * 20))
    bank = 0 if gps else 1
    return (f"E {bank} {prn} {reference.timestamp():.0f} {toc} "
            f"{issue} {clock_issue} {week} 0 0 {gps_utc} " +
            " ".join(f"{value:.17g}" for value in values))


def station(message, bits):
    """Decode reference-station ARP ECEF metres and optional antenna height."""
    station_id = bits.unsigned(12)
    itrf = bits.unsigned(6)
    bits.unsigned(4)
    x = bits.signed(38) * 0.0001
    bits.unsigned(2)
    y = bits.signed(38) * 0.0001
    bits.unsigned(2)
    z = bits.signed(38) * 0.0001
    height = bits.unsigned(16) * 0.0001 if message == 1006 else None
    if bits.remaining >= 8 or not 6_200_000 <= math.hypot(x, y, z) <= 6_600_000:
        raise ValueError("invalid RTCM reference station")
    return {"station_id": station_id, "itrf": itrf, "ecef_m": (x, y, z), "height_m": height}


def msm(message, bits):
    """Decode a native MSM5/MSM7 epoch without using station data as rover observations."""
    system = MSM_SYSTEMS[message // 10]
    high_resolution = message % 10 == 7
    station_id = bits.unsigned(12)
    day = bits.unsigned(3) if system == "GLONASS" else None
    epoch_ms = bits.unsigned(27 if day is not None else 30)
    if (day is not None and (day > 6 or epoch_ms >= 86_401_000)) or epoch_ms >= 604_800_000:
        raise ValueError("invalid RTCM observation epoch")
    more_messages = bool(bits.unsigned(1))
    issue = bits.unsigned(3)
    bits.unsigned(15)
    satellites = [prn for prn in range(1, 65) if bits.unsigned(1)]
    signals = [signal for signal in range(1, 33) if bits.unsigned(1)]
    cells = [(index, signal) for index in range(len(satellites))
             for signal in signals if bits.unsigned(1)]
    ranges = [bits.unsigned(8) for _ in satellites]
    extended = [bits.unsigned(4) for _ in satellites]
    fractions = [bits.unsigned(10) for _ in satellites]
    coarse_rates = [bits.signed(14) for _ in satellites]
    code_bits, phase_bits, lock_bits, cnr_bits = (20, 24, 10, 10) if high_resolution else (15, 22, 4, 6)
    codes = [bits.signed(code_bits) for _ in cells]
    phases = [bits.signed(phase_bits) for _ in cells]
    locks = [bits.unsigned(lock_bits) for _ in cells]
    half_cycles = [bool(bits.unsigned(1)) for _ in cells]
    cnrs = [bits.unsigned(cnr_bits) for _ in cells]
    fine_rates = [bits.signed(15) for _ in cells]
    if bits.remaining >= 8:
        raise ValueError("unexpected data at end of RTCM observations")
    observations = []
    code_exponent = -29 if high_resolution else -24
    phase_exponent = -31 if high_resolution else -29
    for cell_index, (satellite_index, signal) in enumerate(cells):
        coarse_range = ranges[satellite_index]
        code = codes[cell_index]
        phase = phases[cell_index]
        coarse_rate = coarse_rates[satellite_index]
        fine_rate = fine_rates[cell_index]
        rough_m = (coarse_range + fractions[satellite_index] / 1024) * METRES_PER_LIGHT_MILLISECOND
        code_m = None
        phase_m = None
        rate_mps = None
        if coarse_range != 255:
            if code != -(1 << (code_bits - 1)):
                code_m = rough_m + math.ldexp(code, code_exponent) * METRES_PER_LIGHT_MILLISECOND
            if phase != -(1 << (phase_bits - 1)):
                phase_m = rough_m + math.ldexp(phase, phase_exponent) * METRES_PER_LIGHT_MILLISECOND
        if coarse_rate != -8192 and fine_rate != -16384:
            rate_mps = coarse_rate + fine_rate * 0.0001
        observations.append({"prn": satellites[satellite_index], "signal_id": signal,
                             "extended_satellite_info": extended[satellite_index],
                             "pseudorange_m": code_m, "phase_range_m": phase_m,
                             "range_rate_mps": rate_mps, "lock": locks[cell_index],
                             "half_cycle": half_cycles[cell_index],
                             "cn0_dbhz": cnrs[cell_index] / (16 if high_resolution else 1)})
    return {"station_id": station_id, "system": system, "day": day, "epoch_ms": epoch_ms,
            "issue": issue, "more_messages": more_messages, "observations": observations}
