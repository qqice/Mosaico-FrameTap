"""Read a bounded, hashed MCU dump without decoding or modifying its bytes."""
import argparse
import base64
import binascii
from datetime import datetime, timezone
import hashlib
from pathlib import Path
import re
import time

CHUNK_SIZE = 288
MAX_BYTES = 1024 * 1024
MAX_LINE = 8192


class DumpError(ValueError):
    pass


def receive_dump(read, log, timeout, prefix):
    """Return the verified payload and digest; keep the original wire log."""
    marker = prefix.encode("ascii")
    begin = re.compile(marker + rb"_BEGIN bytes=(\d+) sha256=([0-9a-f]{64})(?: .*)?")
    block = re.compile(marker + rb"_DATA (\d+) ([A-Za-z0-9+/=]+)")
    end = time.monotonic() + timeout
    blocks = {}
    pending = b""
    expected = None
    while time.monotonic() < end:
        data = read(4096)
        if not data:
            continue
        log.write(data)
        rows = (pending + data).split(b"\n")
        pending = rows.pop()
        if len(pending) > MAX_LINE:
            raise DumpError("Malformed serial transfer line")
        for row in rows:
            if len(row) > MAX_LINE:
                raise DumpError("Malformed serial transfer line")
            row = row.removesuffix(b"\r")
            if row == marker + b"_NOT_READY":
                raise DumpError("MCU has no requested data ready")
            match = begin.fullmatch(row)
            if match:
                if expected is not None:
                    raise DumpError("Unexpected second transfer header")
                expected = int(match[1])
                if expected > MAX_BYTES:
                    raise DumpError("Refusing an oversized transfer")
                digest = match[2].decode("ascii")
                count = (expected + CHUNK_SIZE - 1) // CHUNK_SIZE
                continue
            if expected is None:
                continue
            match = block.fullmatch(row)
            if match:
                index = int(match[1])
                try:
                    chunk = base64.b64decode(match[2], validate=True)
                except binascii.Error as exc:
                    raise DumpError("Invalid base64 transfer chunk") from exc
                if index >= count or len(chunk) > CHUNK_SIZE:
                    raise DumpError("Invalid transfer chunk")
                if index in blocks and blocks[index] != chunk:
                    raise DumpError("Conflicting transfer chunk")
                blocks[index] = chunk
            if row == marker + b"_END":
                if len(blocks) != count:
                    raise DumpError("Missing transfer chunks")
                raw = b"".join(blocks[i] for i in range(count))
                if len(raw) != expected or hashlib.sha256(raw).hexdigest() != digest:
                    raise DumpError("MCU/host transfer length or SHA-256 mismatch")
                return raw, digest
    raise DumpError("Transfer incomplete")


def dump_main(command, prefix, directory, suffix):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--port")
    parser.add_argument("--timeout", type=int, default=30)
    args = parser.parse_args()
    if not 1 <= args.timeout <= 120:
        parser.error("timeout must be 1..120s")
    import serial
    from serial.tools import list_ports

    ports = [p for p in list_ports.comports() if p.vid == 0x303A and p.pid == 0x4001
             and (not args.port or p.device == args.port)]
    if len(ports) != 1:
        raise SystemExit("Expected one running Mosaico CDC device; re-enumerate its USB port.")
    root = Path(__file__).resolve().parent.parent / "artifacts/mosaico" / directory
    root.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    log_path = root / (stamp + "-transfer.log")
    output_path = root / (stamp + suffix)
    with log_path.open("xb") as log, serial.Serial(ports[0].device, 115200, timeout=.2) as uart:
        uart.write((command + "\n").encode("ascii"))
        uart.flush()
        try:
            raw, digest = receive_dump(uart.read, log, args.timeout, prefix)
        except DumpError as exc:
            raise SystemExit(f"{exc}; raw log retained: {log_path}") from exc
    with output_path.open("xb") as output:
        output.write(raw)
    print(f"{prefix.removeprefix('OFT_')}={output_path}\nSHA256={digest}\nBytes={len(raw)}; host transferred MCU bytes only.")
