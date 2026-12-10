"""Deterministic RINEX, NTRIP, RTCM and SNTP tests using only loopback fixtures."""

from datetime import datetime, timedelta, timezone
from functools import partial
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import gzip
import json
from pathlib import Path
import runpy
import socketserver
import subprocess
import sys
import tempfile
from threading import Event, Thread
import time
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import gnss_assistance_ntrip as ntrip
import gnss_assistance_providers as providers
import gnss_assistance_rtcm as rtcm

IMPORTER = SimpleNamespace(**runpy.run_path(str(ROOT / "scripts" / "import-gnss-navigation.py")))
WEEK = 604800


def pack(fields):
    result = size = 0
    for value, width in fields:
        result = (result << width) | (value & ((1 << width) - 1))
        size += width
    padding = (-size) % 8
    return (result << padding).to_bytes((size + padding) // 8, "big")


def payload_gps(instant):
    native = instant + timedelta(seconds=18)
    week, tow = divmod(int((native - IMPORTER.EPOCHS["G"]).total_seconds()), WEEK)
    toc = tow // 16 - 4
    fields = [(1019, 12), (5, 6), (week, 10), (2, 4), (0, 2), (-2, 14), (53, 8),
              (toc, 16), (-1, 8), (2, 16), (-3, 22), (309, 10),
              (-16, 16), (-4, 16), (200, 32), (0, 16), (10000000, 32),
              (0, 16), (round(5153.5 * (1 << 19)), 32), (toc, 16), (0, 16),
              (100, 32), (0, 16), (640000000, 32), (0, 16), (100, 32),
              (-3, 24), (-2, 8), (0, 6), (0, 2)]
    return pack(fields), toc * 16


def payload_galileo(instant):
    native = instant + timedelta(seconds=18)
    week, tow = divmod(int((native - IMPORTER.EPOCHS["E"]).total_seconds()), WEEK)
    toc = tow // 60 - 2
    fields = [(1046, 12), (22, 6), (week, 12), (800, 10), (20, 8), (-1, 14),
              (toc, 14), (0, 6), (1, 21), (2, 31), (1, 16), (0, 16), (300, 32),
              (0, 16), (1000000, 32), (0, 16), (round(5440 * (1 << 19)), 32),
              (toc, 14), (0, 16), (1, 32), (0, 16), (1, 32), (0, 16), (2, 32),
              (-1, 24), (-10, 10), (15, 10), (0, 3), (0, 3), (0, 2)]
    return pack(fields), toc * 60


def frame(payload):
    message = b"\xd3" + len(payload).to_bytes(2, "big") + payload
    return message + rtcm.crc24q(message).to_bytes(3, "big")


def rnx(instant):
    native = instant + timedelta(seconds=18) - timedelta(minutes=5)
    week, tow = divmod(int((native - IMPORTER.EPOCHS["G"]).total_seconds()), WEEK)
    header = f"{'3.05':>9}{'':11}N" + "\n" + " " * 60 + "END OF HEADER\n"
    coefficient = lambda value: f"{value:19.12E}"
    fields = f"G12 {native:%Y %m %d %H %M %S}" + "".join(map(coefficient, (0, 0, 0)))
    rows = [(24, 0, 0, 0), (0, 0.01, 0, 5153.5), (tow, 0, 0, 0), (0.95, 0, 0, 0),
            (0, 0, week, 0), (0, 0, 0, 24), (tow, 0, 0, 0)]
    return (header + fields + "\n" +
            "".join("    " + "".join(map(coefficient, row)) + "\n" for row in rows)).encode("ascii")


class RINEX(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        if self.path != "/orbit.rnx.gz":
            self.send_error(404)
            return
        response = gzip.compress(rnx(datetime.now(timezone.utc)))
        self.send_response(200)
        for key, value in (("Content-Length", str(len(response))), ("ETag", '"fixture"')):
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(response)


class ConditionalRINEX(RINEX):
    requests = []

    def do_GET(self):
        validator = self.headers.get("If-None-Match")
        self.requests.append(validator)
        if validator == '"fixture"':
            self.send_response(304)
            self.end_headers()
        else:
            super().do_GET()


class RecoveringRINEX(RINEX):
    ready = Event()

    def do_GET(self):
        if not self.ready.is_set():
            self.send_error(503)
            return
        super().do_GET()


class Caster(socketserver.StreamRequestHandler):
    requests = []

    def handle(self):
        request = self.rfile.readline()
        headers = []
        while True:
            line = self.rfile.readline(512)
            if line in (b"", b"\r\n"):
                break
            headers.append(line.strip())
        self.requests.append((request, headers))
        if request.startswith(b"GET / "):
            self.wfile.write(b"SOURCETABLE 200 OK\r\n\r\n"
                             b"STR;EPH;Test;RTCM 3.3;1019(1),1046(1);0;GPS+GAL;LAB;USA;"
                             b"0;0;0;0;TEST;none;N;N;9600;\r\nENDSOURCETABLE\r\n")
            return
        now = datetime.now(timezone.utc)
        data = frame(payload_gps(now)[0]) + frame(payload_galileo(now)[0])
        if b"Ntrip-Version: Ntrip/2.0" in headers:
            self.wfile.write(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n")
            for chunk in (data[:4], data[4:]):
                self.wfile.write(f"{len(chunk):X}\r\n".encode() + chunk + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.wfile.write(b"ICY 200 OK\r\n" + data)


class TimeServer(socketserver.BaseRequestHandler):
    def handle(self):
        request, sock = self.request
        stamp = providers.ntp_timestamp(datetime.now(timezone.utc).timestamp())
        reply = bytes((0x24, 2)) + bytes(22) + request[40:48] + stamp + stamp
        sock.sendto(reply, self.client_address)


class AssistanceProviders(unittest.TestCase):
    def server(self, cls, handler):
        server = cls(("127.0.0.1", 0), handler)
        thread = Thread(target=server.serve_forever, kwargs={"poll_interval": 0.01})
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        return server.server_address[1]

    def test_fragment_crc_and_lnav_galileo_units(self):
        self.assertEqual(rtcm.crc24q(b"123456789"), 0xCDE703)
        now = datetime(2026, 12, 10, 18, 30, tzinfo=timezone.utc)
        gps, toe = payload_gps(now)
        galileo, _ = payload_galileo(now)
        decoder = rtcm.Frames()
        corrupted = frame(gps)[:-1] + bytes((frame(gps)[-1] ^ 1,))
        self.assertEqual(list(decoder.feed(b"noise" + corrupted + frame(galileo)[:7])), [])
        self.assertEqual(list(decoder.feed(frame(galileo)[7:])), [galileo])
        self.assertEqual(decoder.bad_crc, 1)
        bits = rtcm.Bits(gps)
        fields = rtcm.ephemeris(bits.unsigned(12), bits, now, 18, IMPORTER.EPOCHS, 7200).split()
        self.assertEqual(len(fields), 59)
        self.assertEqual(fields[:3], ["E", "0", "5"])
        self.assertEqual(fields[5:7], ["53", "309"])
        self.assertEqual(float(fields[11]), toe)
        self.assertEqual(float(fields[13]), 5153.5)
        self.assertAlmostEqual(float(fields[21]), -2 * 3.141592653589793 / (1 << 43))
        bits = rtcm.Bits(galileo)
        self.assertEqual(rtcm.ephemeris(bits.unsigned(12), bits, now, 18,
                                         IMPORTER.EPOCHS, 7200).split()[:3], ["E", "1", "22"])
        bits = rtcm.Bits(galileo[:-1])
        message = bits.unsigned(12)
        with self.assertRaises(ValueError):
            rtcm.ephemeris(message, bits, now, 18, IMPORTER.EPOCHS, 7200)

    def test_station_and_msm(self):
        station = pack([(88, 12), (7, 6), (0, 4), (63781370000, 38), (0, 2),
                        (0, 38), (0, 2), (0, 38), (17000, 16)])
        self.assertEqual(rtcm.station(1006, rtcm.Bits(station))["ecef_m"], (6378137, 0, 0))
        for message in (1075, 1077):
            high = message == 1077
            fields = [(88, 12), (240, 30), (0, 1), (2, 3), (0, 15),
                      (1 << 63, 64), (1 << 31, 32), (1, 1), (70, 8), (0, 4),
                      (512, 10), (-50, 14), (0, 20 if high else 15), (0, 24 if high else 22),
                      (0, 10 if high else 4), (0, 1), (800 if high else 50, 10 if high else 6),
                      (100, 15)]
            info = rtcm.msm(message, rtcm.Bits(pack(fields)))
            self.assertEqual(info["epoch_ms"], 240)
            observation, = info["observations"]
            self.assertAlmostEqual(observation["pseudorange_m"], 70.5 * 299792.458)
            self.assertAlmostEqual(observation["range_rate_mps"], -49.99)
            self.assertEqual(observation["cn0_dbhz"], 50)

    def test_multi_provider_configuration_and_cache_fallback(self):
        rinex_port = self.server(ThreadingHTTPServer, RINEX)
        caster_port = self.server(socketserver.ThreadingTCPServer, Caster)
        ntp_port = self.server(socketserver.UDPServer, TimeServer)
        with tempfile.TemporaryDirectory() as work:
            profile = Path(work)
            entries = [
                {"name": "archive", "protocol": "rinex",
                 "url": f"http://127.0.0.1:{rinex_port}/orbit.rnx.gz"},
                {"name": "caster-v1", "protocol": "ntrip", "host": "127.0.0.1",
                 "port": caster_port, "version": 1},
                {"name": "caster-v2", "protocol": "ntrip", "host": "127.0.0.1",
                 "port": caster_port, "version": 2, "mountpoint": "EPH"},
                {"name": "time", "protocol": "sntp", "host": "127.0.0.1", "port": ntp_port},
                {"name": "unavailable", "protocol": "rinex",
                 "url": f"http://127.0.0.1:{rinex_port}/missing"},
            ]
            config = profile / providers.CONFIG_FILE
            config.write_text(json.dumps({"version": 1, "providers": entries}), encoding="ascii")
            providers.serve(profile, IMPORTER, once=True)
            status = json.loads((profile / providers.STATUS_FILE).read_text(encoding="ascii"))
            self.assertEqual(status["valid_orbits"], {"GPS": 2, "Galileo": 1, "BeiDou": 0})
            states = {provider["name"]: provider for provider in status["providers"]}
            self.assertEqual(states["unavailable"]["state"], "error")
            self.assertFalse(states["time"]["time_reference"]["rf_sample_anchor"])
            self.assertEqual(states["caster-v2"]["message_counts"], {"1019": 1, "1046": 1})
            self.assertFalse(any(b"GGA" in header for _, headers in Caster.requests for header in headers))
            imported = (profile / "navigation-import.txt").read_bytes()
            config.write_text('{"version":1,"providers":[]}', encoding="ascii")
            providers.serve(profile, IMPORTER, once=True)
            self.assertEqual((profile / "navigation-import.txt").read_bytes(), imported)
            restored = json.loads((profile / providers.STATUS_FILE).read_text(encoding="ascii"))
            self.assertEqual(restored["orbit_sources"], status["orbit_sources"])

    def test_default_provider_and_shared_navigation_download(self):
        with tempfile.TemporaryDirectory() as work:
            profile = Path(work)
            defaults = providers.configuration(profile)
            default, = defaults.values()
            self.assertEqual(default["protocol"], "rinex")
            self.assertTrue(default["url"].startswith("https://igs.bkg.bund.de/"))
            self.assertEqual(defaults, providers.configuration(profile, navigation_only=True))

            ConditionalRINEX.requests.clear()
            port = self.server(ThreadingHTTPServer, ConditionalRINEX)
            url = f"http://127.0.0.1:{port}/orbit.rnx.gz"
            config = {"version": 1, "providers": [
                {"name": "navigation", "protocol": "rinex", "url": url, "priority": 110},
                {"name": "assisted alias", "protocol": "rinex", "url": url, "priority": 100},
                {"name": "time", "protocol": "sntp", "host": "127.0.0.1", "port": 123},
            ]}
            (profile / providers.CONFIG_FILE).write_text(json.dumps(config), encoding="ascii")
            self.assertEqual(set(providers.configuration(profile)), {"navigation", "time"})
            self.assertEqual(set(providers.configuration(profile, navigation_only=True)), {"navigation"})
            providers.serve(profile, IMPORTER, once=True, navigation_only=True)
            self.assertEqual(ConditionalRINEX.requests, [None])

            # A new manager in Assisted shares Warm's persistent download and ephemerides.
            config["providers"].pop()
            (profile / providers.CONFIG_FILE).write_text(json.dumps(config), encoding="ascii")
            providers.serve(profile, IMPORTER, once=True)
            self.assertEqual(ConditionalRINEX.requests, [None])
            status = json.loads((profile / providers.STATUS_FILE).read_text(encoding="ascii"))
            self.assertTrue(status["providers"][0]["cache_reused"])
            self.assertEqual(status["valid_orbits"]["GPS"], 1)

            path = profile / providers.HTTP_CACHE_FILE
            validators = json.loads(path.read_text(encoding="ascii"))
            for entry in validators.values():
                entry["checked"] -= 3600
            path.write_text(json.dumps(validators), encoding="ascii")
            providers.serve(profile, IMPORTER, once=True)
            self.assertEqual(ConditionalRINEX.requests, [None, '"fixture"'])

            # Validators cannot stand in for ephemerides if the local import disappears.
            (profile / "navigation-import.txt").unlink()
            providers.serve(profile, IMPORTER, once=True)
            self.assertEqual(ConditionalRINEX.requests, [None, '"fixture"', None])

    def test_running_manager_recovers_after_provider_reconnects(self):
        RecoveringRINEX.ready.clear()
        port = self.server(ThreadingHTTPServer, RecoveringRINEX)
        with tempfile.TemporaryDirectory() as work:
            profile = Path(work)
            config = {"version": 1, "providers": [{"name": "retry", "protocol": "rinex",
                      "url": f"http://127.0.0.1:{port}/orbit.rnx.gz", "retry_max_seconds": 2}]}
            (profile / providers.CONFIG_FILE).write_text(json.dumps(config), encoding="ascii")
            argv = (sys.executable, "-I", "-B", str(ROOT / "scripts" / "import-gnss-navigation.py"),
                    "--profile", work, "--providers")
            process = subprocess.Popen(argv)
            try:
                def wait_for(state):
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline and process.poll() is None:
                        try:
                            status = json.loads((profile / providers.STATUS_FILE).read_text(encoding="ascii"))
                            if status["providers"][0]["state"] == state:
                                return status
                        except (FileNotFoundError, IndexError):
                            pass
                        time.sleep(0.05)
                    self.fail(f"provider never reached {state}")

                self.assertIn("503", wait_for("error")["providers"][0]["error"])
                RecoveringRINEX.ready.set()
                self.assertEqual(wait_for("ready")["valid_orbits"]["GPS"], 1)
            finally:
                process.terminate()
                process.wait(timeout=5)

    def test_gga_is_opt_in(self):
        position = {"latitude_deg": 45, "longitude_deg": -7, "altitude_m": 200}
        self.assertEqual(ntrip.gga({"gga_position": position}), "")
        sentence = ntrip.gga({"send_position": True, "gga_position": position})
        self.assertIn("4500.000000,N,00700.000000,W", sentence)


if __name__ == "__main__":
    unittest.main()
