"""NTRIP v1/v2 transport for bounded RTCM collection windows."""

from contextlib import contextmanager
from datetime import datetime, timezone
import re
import socket
import time

import gnss_assistance_rtcm as rtcm

MAX_STREAM = 2 * 1024 * 1024


class NtripError(Exception):
    """Public error without network credentials or untrusted response text."""


def valid_mountpoint(value):
    return re.fullmatch(r"[A-Za-z0-9._~-]{1,128}", value) is not None


def gga(provider):
    """Build GGA solely from explicitly authorized, manually supplied coordinates."""
    if not provider.get("send_position", False):
        return ""
    position = provider["gga_position"]

    def coordinate(key, limit, width, positive, negative):
        value = position[key]
        if type(value) not in (int, float) or not -limit <= value <= limit:
            raise NtripError("invalid configured GGA coordinates")
        degrees, minutes = divmod(round(abs(value) * 60, 6), 60)
        return f"{int(degrees):0{width}d}{minutes:09.6f},{positive if value >= 0 else negative}"

    lat = coordinate("latitude_deg", 90, 2, "N", "S")
    lon = coordinate("longitude_deg", 180, 3, "E", "W")
    altitude = position.get("altitude_m", 0)
    if type(altitude) not in (int, float) or not -1500 <= altitude <= 20000:
        raise NtripError("invalid configured GGA altitude")
    sentence = f"GPGGA,{datetime.now(timezone.utc):%H%M%S}.00,{lat},{lon},1,00,99.9,{altitude:.3f},M,,M,,"
    checksum = 0
    for byte in sentence.encode("ascii"):
        checksum ^= byte
    return chr(36) + f"{sentence}*{checksum:02X}"


class Body:
    def __init__(self, stream, version, table):
        self.stream = stream
        self.chunk_remaining = 0
        self.finished = False
        self.chunked = False
        self.length = None
        status = stream.readline(257)
        fields = status.split(maxsplit=2)
        if len(status) > 256 or not status.endswith(b"\n") or len(fields) < 2:
            raise NtripError("malformed NTRIP response")
        protocol, code = fields[:2]
        if code != b"200":
            raise NtripError("NTRIP authentication failed" if code in (b"401", b"403")
                            else "caster rejected the NTRIP request")
        if protocol == b"ICY" and version == 1 and not table:
            return  # Rev1 casters may send the RTCM frame directly after the status line.
        if protocol not in (b"HTTP/1.0", b"HTTP/1.1") and not (table and protocol == b"SOURCETABLE"):
            raise NtripError("unexpected NTRIP response type")
        headers = {}
        remaining = 16384
        while remaining:
            line = stream.readline(min(2049, remaining + 1))
            remaining -= len(line)
            if line in (b"\r\n", b"\n"):
                break
            if len(line) > 2048 or remaining < 0 or not line.endswith(b"\n") or b":" not in line:
                raise NtripError("malformed NTRIP header")
            key, value = line.split(b":", 1)
            key = key.strip().lower()
            if key in (b"content-length", b"transfer-encoding") and key in headers:
                raise NtripError("duplicate NTRIP transfer header")
            headers[key] = value.strip().lower()
        else:
            raise NtripError("NTRIP headers exceed their size limit")
        transfer = headers.get(b"transfer-encoding", b"")
        if transfer not in (b"", b"chunked"):
            raise NtripError("unsupported NTRIP transfer encoding")
        self.chunked = transfer == b"chunked"
        if not self.chunked and b"content-length" in headers:
            length = headers[b"content-length"]
            if not length.isdigit() or len(length) > 12:
                raise NtripError("invalid NTRIP content length")
            self.length = int(length)
        if not table and b"sourcetable" in headers.get(b"content-type", b""):
            raise NtripError("caster returned a sourcetable for the stream request")

    def read(self, size):
        if self.finished or self.length == 0:
            return b""
        if not self.chunked:
            if self.length is not None:
                size = min(size, self.length)
            result = self.stream.read1(size)
            if self.length is not None:
                if not result:
                    raise NtripError("truncated NTRIP body")
                self.length -= len(result)
            return result
        if not self.chunk_remaining:
            header = self.stream.readline(257)
            length = header.split(b";", 1)[0].strip()
            if len(header) > 256 or not header.endswith(b"\r\n") or not re.fullmatch(
                    rb"[0-9A-Fa-f]{1,8}", length):
                raise NtripError("malformed NTRIP chunk")
            self.chunk_remaining = int(length, 16)
            if not self.chunk_remaining:
                self.finished = True
                return b""
        result = self.stream.read1(min(size, self.chunk_remaining))
        if not result:
            raise NtripError("truncated NTRIP chunk")
        self.chunk_remaining -= len(result)
        if not self.chunk_remaining and self.stream.read(2) != b"\r\n":
            raise NtripError("invalid NTRIP chunk terminator")
        return result


@contextmanager
def connection(provider, mountpoint, authorization, tls_context, position=""):
    host, port = provider["host"], provider["port"]
    version = provider.get("version", 2)
    authority = f"[{host}]:{port}" if ":" in host else f"{host}:{port}"
    headers = [f"GET /{mountpoint} HTTP/1.{int(version == 2)}", f"Host: {authority}",
               "User-Agent: NTRIP NGene-EVO", "Connection: close"]
    if version == 2:
        headers.append("Ntrip-Version: Ntrip/2.0")
        if position:
            headers.append("Ntrip-GGA: " + position)
    if authorization:
        headers.append("Authorization: " + authorization)
    with socket.create_connection((host, port), timeout=provider["timeout_seconds"]) as sock:
        secured = tls_context.wrap_socket(sock, server_hostname=host) if tls_context else sock
        with secured, secured.makefile("rb") as stream:
            secured.sendall(("\r\n".join(headers) + "\r\n\r\n").encode("ascii"))
            body = Body(stream, version, not mountpoint)
            if position and version == 1:
                secured.sendall((position + "\r\n").encode("ascii"))
            yield body


def sourcetable(body, timeout):
    content = bytearray()
    deadline = time.monotonic() + timeout
    while len(content) <= 262144 and time.monotonic() < deadline:
        chunk = body.read(4096)
        content.extend(chunk)
        if b"ENDSOURCETABLE" in content or not chunk:
            break
    if len(content) > 262144 or b"ENDSOURCETABLE" not in content.splitlines():
        raise NtripError("incomplete or oversized sourcetable")
    for row in content.decode("ascii", "replace").splitlines():
        fields = row.split(";")
        if (len(fields) >= 18 and fields[0] == "STR" and valid_mountpoint(fields[1]) and
                fields[3].upper().startswith("RTCM 3")):
            messages = {int(code) for code in re.findall(r"(?<!\d)[1-4]\d{3}(?!\d)", fields[4])}
            yield fields[1], messages, fields[11] == "1"


def fetch(provider, instant, importer, auth, tls_context):
    position = gga(provider)
    mountpoint = provider.get("mountpoint")
    if not mountpoint:
        with connection(provider, "", auth, tls_context) as body:
            options = list(sourcetable(body, provider["timeout_seconds"]))
        required = set(provider["required_messages"])
        suitable = [item for item in options if required <= item[1] and (position or not item[2])]
        if not suitable:
            raise NtripError("no mountpoint advertises the required RTCM messages")
        mountpoint = min(suitable, key=lambda item: (item[2], item[0]))[0]
    decoder = rtcm.Frames()
    records, messages, stations, observations = {}, {}, {}, {}
    invalid = received = 0
    started = time.monotonic()
    with connection(provider, mountpoint, auth, tls_context, position) as body:
        latency = time.monotonic() - started
        deadline = time.monotonic() + provider["stream_seconds"]
        while time.monotonic() < deadline and received < MAX_STREAM:
            try:
                chunk = body.read(min(8192, MAX_STREAM - received))
            except TimeoutError:
                if messages:
                    break
                raise
            if not chunk:
                break
            received += len(chunk)
            for payload in decoder.feed(chunk):
                bits = rtcm.Bits(payload)
                message = bits.unsigned(12)
                messages[message] = messages.get(message, 0) + 1
                try:
                    if message in rtcm.EPHEMERIS_MESSAGES:
                        record = rtcm.ephemeris(message, bits, instant, provider["gps_utc_seconds"],
                                                importer.EPOCHS, provider["max_age_seconds"])
                        if record:
                            key = tuple(record.split()[1:3])
                            previous = [records[key]] if key in records else []
                            records[key] = importer.merge_import(previous, [record], instant)[0]
                    elif message in (1005, 1006):
                        info = rtcm.station(message, bits)
                        key = info["station_id"]
                        if key in stations or len(stations) < 4:
                            stations[key] = info
                    elif message // 10 in rtcm.MSM_SYSTEMS and message % 10 in (5, 7):
                        info = rtcm.msm(message, bits)
                        key = (info["station_id"], info["system"])
                        if key in observations or len(observations) < 4:
                            observations[key] = info
                except (ValueError, IndexError):
                    invalid += 1
    if not messages:
        raise NtripError("no valid RTCM frames received")
    return list(records.values()), {
        "mountpoint": mountpoint, "message_counts": messages, "bad_crc": decoder.bad_crc,
        "invalid_payloads": invalid, "connection_latency_ms": round(latency * 1000, 2),
        "stations": list(stations.values()), "station_observations": list(observations.values()),
    }
