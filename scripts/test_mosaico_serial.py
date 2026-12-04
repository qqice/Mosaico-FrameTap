"""Offline tests for the serial diagnostics; no serial module or USB device needed."""
import base64
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import importlib.util
import io
from pathlib import Path
import re
import socket
import struct
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from mosaico_dump_common import DumpError, receive_dump

SCRIPTS = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("mosaico_serial", SCRIPTS / "mosaico-serial.py")
serial_cli = importlib.util.module_from_spec(spec)
spec.loader.exec_module(serial_cli)
REQUEST = "0123456789abcdef"


class CaptureTests(unittest.TestCase):
    def capture(self, args, uart):
        with TemporaryDirectory() as root, redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()) as err:
            path = Path(root) / "cdc.txt"
            rc = serial_cli.capture(args, uart, path, REQUEST)
            return rc, err.getvalue(), path.read_bytes()

    def selftest(self, transcript, *, timeout=1):
        args = serial_cli.parse_args(["--selftest"])
        args.seconds = timeout
        rx = io.BytesIO(transcript)
        tx = io.BytesIO()
        # Fragment actual wire bytes, including the response tag and CR/LF.
        uart = SimpleNamespace(read=lambda n: rx.read(min(n, 11)), write=tx.write)
        result, err, log = self.capture(args, uart)
        self.assertEqual(tx.getvalue(), f"selftest {REQUEST}\n".encode())
        self.assertEqual(log, transcript)
        return result, err

    def test_selftest_pass(self):
        self.assertEqual(self.selftest(f"OFT_SELFTEST request={REQUEST} result=pass\r\n".encode())[0], 0)

    def test_selftest_fail_overrides_old_pass(self):
        old = b"OFT_PROTOCOL tests=78 failures=0 ignored=0\nOFT_SELFTEST request=1111111111111111 result=pass\n"
        reply = f"OFT_SELFTEST request={REQUEST} result=fail\n".encode()
        self.assertNotEqual(self.selftest(old + reply)[0], 0)

    def test_selftest_refused(self):
        reply = b"OFT_TEST_REFUSED disconnect camera and wait for decoder release first\n"
        reply += f"OFT_SELFTEST request={REQUEST} result=refused\n".encode()
        self.assertNotEqual(self.selftest(reply)[0], 0)

    def test_selftest_missing_or_unrelated_result(self):
        for wire in (b"", b"OFT_PROTOCOL tests=78 failures=0 ignored=0\n"
                          b"OFT_SELFTEST request=1111111111111111 result=pass\n"):
            with self.subTest(wire=wire):
                rc, err = self.selftest(wire, timeout=.02)
                self.assertNotEqual(rc, 0)
                self.assertIn("No result for selftest request", err)

    def test_command_write_timeout_is_configured_and_propagates(self):
        def blocked_write(data):
            self.assertEqual(data, b"ble-scan\n")
            raise TimeoutError("serial write timed out")

        uart = SimpleNamespace(open=lambda: None, write=blocked_write, close_count=0)
        def open_serial(**options):
            self.assertEqual(options["write_timeout"], 2.0)
            return uart
        def close_serial():
            uart.close_count += 1
        uart.close = close_serial
        ports = SimpleNamespace(comports=lambda: [SimpleNamespace(vid=0x303A, device="offline")])
        modules = {"serial": SimpleNamespace(Serial=open_serial),
                   "serial.tools": SimpleNamespace(list_ports=ports)}
        with TemporaryDirectory() as root, redirect_stdout(io.StringIO()), patch.dict(sys.modules, modules):
            with patch.object(serial_cli, "__file__", str(Path(root) / "scripts/mosaico-serial.py")):
                with self.assertRaisesRegex(TimeoutError, "serial write timed out"):
                    serial_cli.main(["--ble-scan"])
        self.assertEqual(uart.close_count, 1)

    def test_download_read_exception_is_not_success(self):
        args = serial_cli.parse_args(["--enter-download"])
        reader, peer = socket.socketpair()
        with reader, peer:
            reader.close()  # Real failed read from the OS, no USB or patched SerialException.
            rc, err, _ = self.capture(args, SimpleNamespace(read=reader.recv))
        self.assertNotEqual(rc, 0)
        self.assertIn("ROM download mode not verified", err)
        self.assertIn("serial read failed", err)

    def test_download_cancellation_is_not_success(self):
        args = serial_cli.parse_args(["--enter-download"])
        wire = b"OFT_DOWNLOAD cancelled: shutdown unconfirmed, stage=2 wifi_rc=0x0\n"
        rc, err, log = self.capture(args, io.BytesIO(wire))
        self.assertNotEqual(rc, 0)
        self.assertIn("shutdown unconfirmed", err)
        self.assertEqual(log, wire)

    def test_guided_fault_uses_semantic_label(self):
        self.assertTrue(serial_cli.guided_fault("OFT_UDP_STATUS state=fault"))
        self.assertTrue(serial_cli.guided_fault("Guru Meditation Error"))
        self.assertFalse(serial_cli.guided_fault("OFT_UDP state=5 port=0"))
        self.assertFalse(serial_cli.guided_fault("OFT_UDP_DETAIL Session ready; motion requires physical test"))

    def test_firmware_command_table_matches_cli(self):
        source = (SCRIPTS.parent / "firmware/esp_mosaico/main/main.c").read_text(encoding="utf-8")
        names = re.findall(r'^    \{"([^"]+)", SERIAL_', source, re.M)
        self.assertEqual(len(names), len(set(names)))
        cases = [(name, [f"--{name}"]) for name in serial_cli.FIXED_ACTIONS]
        cases += [(f"{family}-{value}", [f"--{family}", value])
                  for family, (choices, _) in serial_cli.ACTION_CHOICES.items() for value in choices]
        self.assertEqual(set(names), {name for name, _ in cases} | {"selftest", "preview-dump", "sample-dump"})
        for command, argv in cases:
            with self.subTest(command=command):
                self.assertEqual(serial_cli.action_command(serial_cli.parse_args(argv)), command)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            serial_cli.parse_args(["--selftest", "--video", "keyframe"])


def dump_fixture(prefix, payload, metadata):
    # The exact printf wire forms in oft_video.cpp, with synthetic offline bytes.
    digest = hashlib.sha256(payload).hexdigest()
    begin = f"{prefix}_BEGIN bytes={len(payload)} sha256={digest} {metadata}\r\n".encode()
    blocks = [f"{prefix}_DATA {i // 288} ".encode() + base64.b64encode(payload[i:i + 288]) + b"\r\n"
              for i in range(0, len(payload), 288)]
    return begin, blocks, f"{prefix}_END\r\n".encode()


class DumpTests(unittest.TestCase):
    # Small top-down 24-bit BMP, with the same header layout as oft_video_dump.
    pixels = b"\x00\x80\xff" * (16 * 6)
    bmp = struct.pack("<2sI4xIIiiHH24x", b"BM", 54 + len(pixels), 54, 40, 16, -6, 1, 24) + pixels
    sample = bytes.fromhex("000000016742c00a0000000168ce3c800000000165") + b"\x55" * 291

    def receive(self, prefix, wire):
        source = io.BytesIO(wire)
        log = io.BytesIO()
        data, digest = receive_dump(lambda n: source.read(min(n, 73)), log, 1, prefix)
        self.assertEqual(log.getvalue(), wire)
        return data, digest

    def test_preview_dump(self):
        begin, blocks, end = dump_fixture("OFT_IMAGE", self.bmp, "generation=42")
        wire = begin + blocks[1] + blocks[0] + blocks[1] + end
        self.assertEqual(self.receive("OFT_IMAGE", wire), (self.bmp, hashlib.sha256(self.bmp).hexdigest()))

    def test_sample_dump(self):
        begin, blocks, end = dump_fixture("OFT_SAMPLE", self.sample, "source_us=1234567")
        self.assertEqual(self.receive("OFT_SAMPLE", begin + b"".join(blocks) + end),
                         (self.sample, hashlib.sha256(self.sample).hexdigest()))

    def test_conflicting_chunk(self):
        begin, blocks, end = dump_fixture("OFT_IMAGE", self.bmp, "generation=42")
        with self.assertRaisesRegex(DumpError, "Conflicting transfer chunk"):
            self.receive("OFT_IMAGE", begin + blocks[0] + b"OFT_IMAGE_DATA 0 AAAA\r\n" + blocks[1] + end)

    def test_sha256_mismatch(self):
        begin, _, end = dump_fixture("OFT_SAMPLE", self.sample, "source_us=1234567")
        _, blocks, _ = dump_fixture("OFT_SAMPLE", self.sample[:-1] + b"\xff", "source_us=1234567")
        with self.assertRaisesRegex(DumpError, "SHA-256 mismatch"):
            self.receive("OFT_SAMPLE", begin + b"".join(blocks) + end)

    def test_transfer_bounds(self):
        begin, blocks, end = dump_fixture("OFT_IMAGE", self.bmp, "generation=42")
        for wire, message in (
            (begin.replace(f"bytes={len(self.bmp)}".encode(), b"bytes=1048577"), "oversized"),
            (begin + blocks[0] + end, "Missing transfer chunks"),
            (b"x" * 8193 + b"\n", "Malformed serial transfer line"),
        ):
            with self.subTest(message=message), self.assertRaisesRegex(DumpError, message):
                self.receive("OFT_IMAGE", wire)


if __name__ == "__main__":
    unittest.main()
