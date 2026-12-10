"""Profile-configured A-GNSS provider supervision and normalized snapshot publication."""

from base64 import b64encode
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
from hashlib import sha256
from http.client import HTTPException
import json
import os
from pathlib import Path
import re
import socket
import ssl
import struct
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.parse import quote, urlsplit
from urllib.request import build_opener, HTTPRedirectHandler, HTTPSHandler, Request

import gnss_assistance_ntrip as ntrip

MAX_PROVIDERS = 8
CONFIG_FILE = "assistance-providers.json"
STATUS_FILE = "assistance-status.json"
HTTP_CACHE_FILE = "assistance-http-cache.json"
TIME_FILE = "assistance-time.txt"
GPS_EPOCH = datetime(1980, 1, 6, tzinfo=timezone.utc)
NTP_UNIX_DELTA = 2208988800


class ProviderError(Exception):
    """Diagnostic without credentials or untrusted response text."""


def bounded_json(path, limit=65536):
    with path.open("rb") as stream:
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise ValueError("provider configuration exceeds its size limit")
    return json.loads(raw)


def atomic_text(profile, filename, content):
    with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", dir=profile,
                                     prefix=".navigation-import-", suffix=".tmp",
                                     delete=False) as stream:
        temporary = Path(stream.name)
        try:
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
            stream.close()
            os.replace(temporary, profile / filename)
        finally:
            temporary.unlink(missing_ok=True)


def number(item, key, default, lower, upper):
    value = item.get(key, default)
    if type(value) not in (int, float) or not lower <= value <= upper:
        raise ValueError(f"{key} must be in [{lower}, {upper}]")
    return value


def text(item, key, default="", maximum=2048):
    value = item.get(key, default)
    if not isinstance(value, str) or len(value) > maximum or any(ord(char) < 32 for char in value):
        raise ValueError(f"invalid {key}")
    return value


def flag(item, key, default=False):
    value = item.get(key, default)
    if not isinstance(value, bool):
        raise ValueError(f"{key} must be true or false")
    return value


def configuration(profile, navigation_only=False):
    try:
        config = bounded_json(profile / CONFIG_FILE)
    except FileNotFoundError:
        config = bounded_json(Path(__file__).with_name("assistance-providers.default.json"))
    if not isinstance(config, dict) or type(config.get("version")) is not int or config["version"] != 1:
        raise ValueError("unsupported provider configuration version")
    gps_utc = number(config, "gps_utc_seconds", 18, 14, 60)
    if int(gps_utc) != gps_utc:
        raise ValueError("gps_utc_seconds must be an integer")
    entries = config.get("providers")
    if not isinstance(entries, list) or len(entries) > MAX_PROVIDERS:
        raise ValueError(f"configure at most {MAX_PROVIDERS} provider entries")
    providers = {}
    seen = set()
    for item in entries:
        if not isinstance(item, dict):
            raise ValueError("each provider must be an object")
        name = text(item, "name", maximum=64)
        if not name or name in seen:
            raise ValueError("provider names must be nonempty and unique")
        seen.add(name)
        if not flag(item, "enabled", True):
            continue
        provider = dict(item, gps_utc_seconds=int(gps_utc))
        protocol = text(provider, "protocol", maximum=16)
        if protocol not in ("rinex", "ntrip", "sntp"):
            raise ValueError("unsupported provider protocol")
        if navigation_only and protocol != "rinex":
            continue
        provider["priority"] = number(provider, "priority", 100, 0, 100000)
        provider["timeout_seconds"] = number(provider, "timeout_seconds", 8, 0.1, 60)
        provider["interval_seconds"] = number(provider, "interval_seconds",
                                              30 if protocol == "ntrip" else 300, 2, 86400)
        provider["retry_max_seconds"] = number(provider, "retry_max_seconds", 300, 2, 86400)
        provider["max_age_seconds"] = number(provider, "max_age_seconds", 7200, 1, 7200)
        if protocol == "rinex":
            if bool(text(provider, "url")) == bool(text(provider, "file")):
                raise ValueError("RINEX requires one URL template or local file")
        else:
            host = text(provider, "host", maximum=253)
            if not re.fullmatch(r"[a-zA-Z0-9.:-]+", host) or host.startswith("-"):
                raise ValueError("invalid provider hostname")
            port = number(provider, "port", 123 if protocol == "sntp" else 2101, 1, 65535)
            if int(port) != port:
                raise ValueError("port must be an integer")
            provider["port"] = int(port)
        if protocol == "ntrip":
            version = provider.get("version", 2)
            if type(version) is not int or version not in (1, 2):
                raise ValueError("NTRIP version must be 1 or 2")
            flag(provider, "tls")
            flag(provider, "send_position")
            provider["stream_seconds"] = number(provider, "stream_seconds", 12, 0.5, 120)
            mountpoint = text(provider, "mountpoint", maximum=128)
            if mountpoint and not ntrip.valid_mountpoint(mountpoint):
                raise ValueError("invalid NTRIP mountpoint")
            required = provider.get("required_messages", [1019, 1046])
            if (not isinstance(required, list) or len(required) > 32 or
                    any(type(value) is not int or not 1 <= value <= 4095 for value in required)):
                raise ValueError("required_messages must contain RTCM message numbers")
            provider["required_messages"] = required
        providers[name] = provider
    selected, sources = {}, set()
    for name, provider in sorted(providers.items(), key=lambda entry: -entry[1]["priority"]):
        if provider["protocol"] == "rinex":
            source = rinex_key(provider)
            if source in sources:
                continue
            sources.add(source)
        selected[name] = provider
    return selected


def profile_file(profile, filename):
    path = Path(filename)
    return path if path.is_absolute() else profile / path


def tls_context(profile, provider):
    filename = text(provider, "ca_file")
    return ssl.create_default_context(cafile=str(profile_file(profile, filename)) if filename else None)


def authorization(provider, secure):
    auth = text(provider, "auth", "none", 16)
    if auth == "none":
        return None
    if not secure and not flag(provider, "allow_cleartext_auth"):
        raise ProviderError("credentials require TLS or explicit cleartext authorization")
    variable = text(provider, "credential_env", maximum=128)
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", variable):
        raise ProviderError("a credential environment variable is required")
    secret = os.environ.get(variable, "")
    if not secret or "\r" in secret or "\n" in secret or len(secret) > 4096:
        raise ProviderError("provider credential is missing or invalid")
    if auth == "basic":
        username = text(provider, "username", maximum=256)
        if not username or ":" in username:
            raise ProviderError("invalid username for Basic authentication")
        return "Basic " + b64encode(f"{username}:{secret}".encode()).decode("ascii")
    if auth == "bearer" and re.fullmatch(r"[\x21-\x7e]+", secret):
        return "Bearer " + secret
    raise ProviderError("unsupported authentication or credential format")


def expand_template(template, instant, provider):
    native_seconds = (instant - GPS_EPOCH).total_seconds() + provider["gps_utc_seconds"]
    values = {"year": instant.strftime("%Y"), "doy": instant.strftime("%j"),
              "week": str(int(native_seconds // 604800)), "hour": instant.strftime("%H"),
              "constellation": text(provider, "constellation", "M", 16),
              "product": text(provider, "product", maximum=80),
              "format": text(provider, "format", "rnx", 16)}

    def component(match):
        if match.group(1) not in values:
            raise ProviderError("unknown RINEX URL template component")
        return quote(values[match.group(1)], safe="-._~")

    result = re.sub(r"\{([a-z]+)\}", component, template)
    if "{" in result or "}" in result:
        raise ProviderError("invalid RINEX URL template")
    return result


class SafeRedirect(HTTPRedirectHandler):
    def redirect_request(self, request, stream, code, message, headers, new_url):
        previous_scheme = urlsplit(request.full_url).scheme
        scheme = urlsplit(new_url).scheme
        if scheme not in ("http", "https") or (previous_scheme == "https" and scheme != "https"):
            raise ProviderError("insecure download redirect")
        return super().redirect_request(request, stream, code, message, headers, new_url)


def download(response, maximum, timeout):
    deadline = time.monotonic() + timeout
    out = bytearray()
    while len(out) <= maximum and time.monotonic() <= deadline:
        chunk = response.read1(min(16384, maximum + 1 - len(out)))
        if not chunk:
            return bytes(out)
        out.extend(chunk)
    raise ProviderError("download exceeded its size or time limit")


def rinex_key(provider):
    """Identify a RINEX source independently of its display name and purpose."""
    fields = ("url", "file", "auth", "username", "credential_env", "ca_file",
              "allow_cleartext_auth", "constellation", "product", "format", "gps_utc_seconds")
    defaults = {"auth": "none", "constellation": "M", "format": "rnx",
                "allow_cleartext_auth": False}
    identity = tuple(provider.get(field, defaults.get(field, "")) for field in fields)
    return sha256(json.dumps(identity, ensure_ascii=True).encode("ascii")).hexdigest()


def read_http_cache(profile):
    try:
        cache = bounded_json(profile / HTTP_CACHE_FILE, 131072)
        if isinstance(cache, dict):
            return {key: entry for key, entry in cache.items()
                    if re.fullmatch(r"[a-f0-9]{64}", key) and isinstance(entry, dict)}
    except (OSError, ValueError):
        pass
    return {}


def cached_rinex_available(profile, importer, state, endpoint, instant):
    if state.get("endpoint") != endpoint:
        return False
    expiry = state.get("expires")
    hashes = state.get("orbits")
    if (type(expiry) not in (int, float) or not instant.timestamp() < expiry or
            not isinstance(hashes, list) or not 1 <= len(hashes) <= 256):
        return False
    try:
        received = importer.read_import(profile / "navigation-import.txt")
    except (OSError, ValueError):
        return False
    fresh = importer.merge_import([], received, instant)
    return any(record_digest(identity(line)) in hashes for line in fresh if line.startswith("E "))


def rinex(profile, provider, instant, importer, state):
    if text(provider, "file"):
        body = importer.contents(profile_file(profile, provider["file"]))
        return list(importer.convert(body, instant, provider["gps_utc_seconds"])), {}
    url = expand_template(provider["url"], instant, provider)
    parsed = urlsplit(url)
    if parsed.scheme not in ("http", "https") or not parsed.hostname or parsed.username is not None:
        raise ProviderError("RINEX URL must be HTTP(S) without embedded credentials")
    endpoint = sha256(url.encode()).hexdigest()
    cached = cached_rinex_available(profile, importer, state, endpoint, instant)
    wall = time.time()
    checked = state.get("checked")
    if cached and type(checked) in (int, float) and 0 <= wall - checked < provider["interval_seconds"]:
        remaining = min(provider["interval_seconds"] - (wall - checked),
                        state["expires"] - instant.timestamp())
        return [], {"unchanged": True, "cache_reused": True,
                    "last_success_unix_s": checked, "refresh_after_seconds": max(0.1, remaining)}

    request = Request(url, headers={"Accept-Encoding": "identity", "User-Agent": "NGene-EVO"})
    auth = authorization(provider, parsed.scheme == "https")
    if auth:
        request.add_unredirected_header("Authorization", auth)
    if cached:
        for field, header in (("etag", "If-None-Match"), ("modified", "If-Modified-Since")):
            value = state.get(field)
            if isinstance(value, str) and re.fullmatch(r"[\x20-\x7e]{1,512}", value):
                request.add_header(header, value)
    timeout = provider["timeout_seconds"]
    opener = build_opener(SafeRedirect(), HTTPSHandler(context=tls_context(profile, provider)))
    try:
        with opener.open(request, timeout=timeout) as response:
            data = download(response, importer.MAX_INPUT, timeout)
            etag = response.headers.get("ETag", "")[:512]
            modified = response.headers.get("Last-Modified", "")[:512]
    except HTTPError as error:
        if error.code == 304 and cached:
            state["checked"] = wall
            remaining = state["expires"] - instant.timestamp()
            return [], {"unchanged": True, "refresh_after_seconds": max(0.1, remaining)}
        raise ProviderError(f"HTTP {error.code}") from error
    body = importer.decode_contents(data)
    lines = list(importer.convert(body, instant, provider["gps_utc_seconds"]))
    expirations = [float(line.split()[3]) + provider["max_age_seconds"]
                   for line in lines if line.startswith("E ")]
    if expirations:
        state.clear()
        state.update(endpoint=endpoint, etag=etag, modified=modified, checked=wall,
                     expires=max(expirations), orbits=[record_digest(identity(line))
                                                      for line in lines if line.startswith("E ")])
    return lines, {}


def ntp_timestamp(unix_seconds):
    native = unix_seconds + NTP_UNIX_DELTA
    seconds, fraction = divmod(native, 1)
    return struct.pack("!II", int(seconds) & 0xFFFFFFFF, int(fraction * (1 << 32)))


def ntp_unix(data, pivot):
    seconds, fraction = struct.unpack("!II", data)
    era = round((pivot + NTP_UNIX_DELTA - seconds) / (1 << 32))
    return seconds + era * (1 << 32) + fraction / (1 << 32) - NTP_UNIX_DELTA


def sntp(provider):
    """Estimate coarse UTC and uncertainty. This measurement has no RF sample anchor."""
    addresses = socket.getaddrinfo(provider["host"], provider["port"], type=socket.SOCK_DGRAM)
    for family, kind, protocol, _, address in addresses[:4]:
        try:
            with socket.socket(family, kind, protocol) as udp:
                udp.settimeout(provider["timeout_seconds"])
                udp.connect(address)
                sent = time.time()
                monotonic_sent = time.monotonic()
                stamp = ntp_timestamp(sent)
                udp.send(b"\x23" + bytes(39) + stamp)
                reply = udp.recv(512)
                received = time.time()
                elapsed = time.monotonic() - monotonic_sent
                break
        except OSError:
            continue
    else:
        raise ProviderError("SNTP server did not reply")
    if (len(reply) < 48 or reply[0] >> 6 == 3 or (reply[0] & 7) != 4 or
            ((reply[0] >> 3) & 7) not in (3, 4) or not 1 <= reply[1] <= 15 or
            reply[24:32] != stamp or not any(reply[32:40]) or not any(reply[40:48]) or
            abs((received - sent) - elapsed) > 0.05):
        raise ProviderError("invalid or unsynchronized SNTP reply")
    server_receive = ntp_unix(reply[32:40], received)
    server_send = ntp_unix(reply[40:48], received)
    server_processing = server_send - server_receive
    delay = elapsed - server_processing
    if not 0 <= server_processing <= elapsed + 0.001 or delay < -0.001:
        raise ProviderError("inconsistent SNTP timestamps")
    root_delay = struct.unpack("!i", reply[4:8])[0] / 65536
    root_dispersion = struct.unpack("!I", reply[8:12])[0] / 65536
    offset = ((server_receive - sent) + (server_send - received)) / 2
    uncertainty = (max(0, delay) + max(0, root_delay)) / 2 + root_dispersion + 0.001
    return [], {"time_reference": {"source": "sntp", "utc_unix_s": received + offset,
            "offset_s": offset, "uncertainty_s": uncertainty, "delay_s": max(0, delay),
            "stratum": reply[1], "measured_unix_s": received, "rf_sample_anchor": False}}


def fetch(profile, provider, importer, state, offset):
    name = provider["name"]
    protocol = provider["protocol"]
    started = time.monotonic()
    now = datetime.now(timezone.utc) + timedelta(seconds=offset)
    try:
        if protocol == "rinex":
            lines, details = rinex(profile, provider, now, importer, state)
            if not lines and not details.get("unchanged"):
                raise ProviderError("RINEX contains no current compatible ephemerides")
        elif protocol == "ntrip":
            secure = flag(provider, "tls")
            lines, details = ntrip.fetch(provider, now, importer,
                                         authorization(provider, secure),
                                         tls_context(profile, provider) if secure else None)
        else:
            lines, details = sntp(provider)
        return lines, {
            "name": name, "protocol": protocol, "state": "ready", "records": len(lines),
            "latency_ms": round((time.monotonic() - started) * 1000, 2), **details,
        }
    except (ProviderError, ntrip.NtripError) as error:
        reason = str(error)
    except ssl.SSLError:
        reason = "TLS verification or negotiation failed"
    except TimeoutError:
        reason = "provider timed out"
    except URLError as error:
        reason = ("TLS verification or negotiation failed" if isinstance(error.reason, ssl.SSLError)
                  else "provider connection failed")
    except (OSError, EOFError, HTTPException):
        reason = "provider I/O failed"
    except (ValueError, KeyError, TypeError, OverflowError):
        reason = "provider data or configuration is invalid"
    return [], {"name": name, "protocol": protocol, "state": "error", "error": reason}


def identity(line):
    fields = line.split()
    return tuple(fields[:9] + fields[11:39])


def record_digest(record):
    return sha256(" ".join(record).encode("ascii")).hexdigest()


def restore_provenance(profile, importer):
    """Reuse the previous source label only when it matches the cached orbit and clock."""
    try:
        with (profile / STATUS_FILE).open("rb") as stream:
            payload = stream.read(262145)
        if len(payload) > 262144:
            return {}
        sources = json.loads(payload)["orbit_sources"]
        result = {}
        for line in importer.read_import(profile / "navigation-import.txt"):
            if not line.startswith("E "):
                continue
            fields = line.split()
            if len(fields) != 59:
                continue
            record = identity(line)
            summary = sources.get(f"{fields[1]}:{fields[2]}", {})
            label = summary.get("source")
            if (isinstance(label, str) and len(label) <= 80 and
                    summary.get("record_sha256") == record_digest(record)):
                result[record] = label
        return result
    except (OSError, ValueError, UnicodeError, KeyError, TypeError, AttributeError):
        return {}


def publish(profile, importer, available, statuses, provenance, config_error, clock):
    """Keep the freshest coherent orbit/clock and preserve source identity for equal tuples."""
    instant = datetime.now(timezone.utc) + timedelta(seconds=clock[1] if clock else 0)
    destination = profile / "navigation-import.txt"
    try:
        previous = importer.read_import(destination)
    except ValueError:
        previous = []
    incoming, candidates = [], {}
    for provider, lines in sorted(available.values(), key=lambda entry: (-entry[0]["priority"],
                                                                         entry[0]["name"])):
        for line in lines:
            age = instant.timestamp() - float(line.split()[3])
            if 0 <= age <= provider["max_age_seconds"]:
                incoming.append(line)
                label = provider["name"] + ":" + provider["protocol"]
                candidates.setdefault(identity(line), label)
    merged = importer.merge_import(previous, incoming, instant)
    if merged != previous:
        atomic_text(profile, "navigation-import.txt", "NGNAV1\n" + "\n".join(merged) + "\n")
    orbit_sources, origins = {}, {}
    counts = {"GPS": 0, "Galileo": 0, "BeiDou": 0}
    for line in merged:
        if not line.startswith("E "):
            continue
        fields = line.split()
        record = identity(line)
        source = candidates.get(record, provenance.get(record, "cache"))
        origins[record] = source
        counts[("GPS", "Galileo", "BeiDou")[int(fields[1])]] += 1
        orbit_sources[f"{fields[1]}:{fields[2]}"] = {
            "source": source, "issue": int(fields[5]), "reference_unix_s": float(fields[3]),
            "record_sha256": record_digest(record),
        }
    status = {"version": 1, "updated_unix_s": instant.timestamp(), "providers": list(statuses.values()),
              "valid_orbits": counts, "orbit_sources": orbit_sources}
    if config_error:
        status["configuration_error"] = config_error
    payload = json.dumps(status, ensure_ascii=True, separators=(",", ":"), allow_nan=False)
    if len(payload) > 262144:
        status["providers"] = [{key: value for key, value in item.items()
                                if key != "station_observations"} for item in status["providers"]]
        payload = json.dumps(status, ensure_ascii=True, separators=(",", ":"), allow_nan=False)
    atomic_text(profile, STATUS_FILE, payload + "\n")
    clock_line = "NGTIME1\n" + (" ".join(f"{value:.17g}" for value in clock) if clock else "") + "\n"
    try:
        with (profile / TIME_FILE).open("rb") as stream:
            unchanged_clock = stream.read(160) == clock_line.encode("ascii")
    except FileNotFoundError:
        unchanged_clock = False
    if not unchanged_clock:
        atomic_text(profile, TIME_FILE, clock_line)
    return origins


def select_clock(statuses, configurations):
    """Select the lowest reported uncertainty among current, plausible SNTP samples."""
    now = time.time()
    candidates = []
    for name, status in statuses.items():
        reference = status.get("time_reference")
        if not reference or name not in configurations:
            continue
        measured = reference["measured_unix_s"]
        offset = reference["offset_s"]
        uncertainty = reference["uncertainty_s"]
        life = min(300, 2 * configurations[name]["interval_seconds"])
        if 0 <= now - measured <= life and abs(offset) <= 300 and 0 < uncertainty <= 1:
            candidates.append((measured, offset, uncertainty, life))
    return min(candidates, key=lambda clock: (clock[2], -clock[0]), default=None)


def serve(profile, importer, once=False, navigation_only=False):
    """Run one bounded future per provider with backoff and atomic cache updates."""
    statuses, configurations, futures, results, schedules = {}, {}, {}, {}, {}
    provenance = restore_provenance(profile, importer)
    http_cache = read_http_cache(profile)
    cache_dirty = False
    next_config = next_publish = 0.0
    config_error = None
    with ThreadPoolExecutor(max_workers=MAX_PROVIDERS) as executor:
        while True:
            now = time.monotonic()
            changed = False
            if now >= next_config:
                try:
                    configurations = configuration(profile, navigation_only)
                    config_error = None
                except (OSError, ValueError, UnicodeError) as error:
                    configurations = {}
                    config_error = str(error)
                next_config = now + 2
                for name in set(schedules) - configurations.keys():
                    del schedules[name]
                    statuses.pop(name, None)
                    results.pop(name, None)
                    changed = True
            for name, (future, submitted) in tuple(futures.items()):
                if not future.done():
                    continue
                del futures[name]
                if configurations.get(name) != submitted:
                    continue
                lines, status = future.result()
                schedule = schedules[name]
                completed = time.time()
                if status["state"] == "error":
                    schedule["failures"] += 1
                    failures = schedule["failures"]
                    delay = min(submitted["retry_max_seconds"], 2 ** min(failures, 16))
                    status["failures"] = failures
                    for key in ("last_success_unix_s", "time_reference"):
                        if key in statuses[name]:
                            status[key] = statuses[name][key]
                else:
                    schedule["failures"] = 0
                    delay = min(submitted["interval_seconds"],
                                status.pop("refresh_after_seconds", submitted["interval_seconds"]))
                    status.setdefault("last_success_unix_s", completed)
                    if submitted["protocol"] == "rinex" and schedule["cache"]:
                        key = rinex_key(submitted)
                        if http_cache.get(key) != schedule["cache"]:
                            http_cache[key] = dict(schedule["cache"])
                            cache_dirty = True
                    if lines:
                        results[name] = (submitted, lines)
                schedule["due"] = now + delay
                status["completed_unix_s"] = completed
                status["next_attempt_unix_s"] = completed + delay
                statuses[name] = status
                changed = True
            clock = select_clock(statuses, configurations)
            for name, provider in configurations.items():
                if name in futures:
                    continue
                schedule = schedules.get(name)
                if not schedule or schedule["configuration"] != provider:
                    cache = (dict(http_cache.get(rinex_key(provider), {}))
                             if provider["protocol"] == "rinex" else {})
                    schedule = {"due": 0, "configuration": provider, "failures": 0,
                                "cache": cache, "attempted": False}
                    schedules[name] = schedule
                    statuses[name] = {"name": name, "protocol": provider["protocol"], "state": "waiting"}
                    results.pop(name, None)
                    changed = True
                if now >= schedule["due"] and not (once and schedule["attempted"]):
                    offset = clock[1] if clock else 0
                    future = executor.submit(fetch, profile, provider, importer, schedule["cache"], offset)
                    futures[name] = future, provider
                    schedule["attempted"] = True
            if changed or now >= next_publish or (once and not futures):
                try:
                    provenance = publish(profile, importer, results, statuses, provenance, config_error, clock)
                    if cache_dirty:
                        active_keys = {rinex_key(provider) for provider in configurations.values()
                                       if provider["protocol"] == "rinex"}
                        http_cache = {key: value for key, value in http_cache.items() if key in active_keys}
                        atomic_text(profile, HTTP_CACHE_FILE, json.dumps(http_cache, ensure_ascii=True) + "\n")
                        cache_dirty = False
                except (OSError, UnicodeError, ValueError):
                    # An interrupted external import or temporary sharing lock can be retried.
                    if once:
                        raise
                next_publish = now + 5
            if once and not futures:
                break
            time.sleep(0.10)
