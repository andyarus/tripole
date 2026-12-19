#!/usr/bin/env python3
"""Synthetic, half-duplex request/reply over a private Linux PTY pair."""
import argparse
import binascii
import errno
import math
import os
from pathlib import Path
import select
import socket
import struct
import termios
import time
import tty

VECTORS = Path(__file__).resolve().parents[1] / "vectors"
CASES = tuple(f"{group}{i:02}" for group, n in (("G", 8), ("O", 2), ("E", 4))
              for i in range(1, n + 1))
MAX_REPLY = 128 * 1024  # Includes E02, intentionally above the TRP1 size limit.


def _configure(fd):
    tty.setraw(fd, termios.TCSANOW)
    config = termios.tcgetattr(fd)
    config[2] &= ~(termios.CSIZE | termios.PARENB | termios.CSTOPB | termios.CRTSCTS)
    config[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD
    config[4] = config[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, config)


def _seal(data):
    return data + struct.pack(">H", binascii.crc_hqx(data, 0xFFFF))


def _unseal(packet):
    if len(packet) < 2 or _seal(packet[:-2]) != packet:
        raise ValueError("serial CRC mismatch")
    return packet[:-2]


def _read(fd, size, deadline):
    data = bytearray()
    while len(data) < size:
        left = deadline - time.monotonic()
        if left <= 0 or not select.select([fd], [], [], left)[0]:
            raise TimeoutError("serial read timed out")
        try:
            part = os.read(fd, size - len(data))
        except BlockingIOError:
            continue
        except OSError as error:
            if error.errno == errno.EIO:
                raise EOFError("serial peer disconnected") from error
            raise
        if not part:
            raise EOFError("serial peer disconnected")
        data.extend(part)
    return bytes(data)


def _transfer(sender, receiver, packet, fragment, deadline):
    # Cooperative endpoints. Each partial write is read before the next write,
    # so even the oversized test vector cannot fill the PTY and deadlock.
    received = bytearray()
    while len(received) < len(packet):
        left = deadline - time.monotonic()
        if left <= 0 or not select.select([], [sender], [], left)[1]:
            raise TimeoutError("serial write timed out")
        offset = len(received)
        try:
            count = os.write(sender, packet[offset:offset + fragment])
        except BlockingIOError:
            continue
        if count == 0:
            raise EOFError("serial peer disconnected")
        received.extend(_read(receiver, count, deadline))
    return bytes(received)


def _instrument(request):
    query = _unseal(request)
    if len(query) != 5 or query[:2] != b"\x01R":
        raise ValueError("unsupported serial request")
    name = query[2:].decode("ascii")
    if name not in CASES:
        raise ValueError("unknown test case")
    with (VECTORS / (name + ".trp")).open("rb") as file:
        payload = file.read(MAX_REPLY + 1)
    if not 0 < len(payload) <= MAX_REPLY:
        raise ValueError("invalid serial payload size")
    return _seal(b"\x01r" + struct.pack(">I", len(payload)) + payload)


def serial_frame(name, fragment=7, timeout=2.0, *, fault=None):
    """Run one synthetic poll. Return the inner frame including intentional errors."""
    if name not in CASES or not isinstance(fragment, int) or not 1 <= fragment <= 4096:
        raise ValueError("invalid case or fragment")
    if not math.isfinite(timeout) or not 0 < timeout <= 60:
        raise ValueError("timeout outside (0, 60]")
    if fault not in (None, "crc", "silent", "disconnect"):
        raise ValueError("unknown line fault")
    instrument, host = os.openpty()
    try:
        _configure(host)
        os.set_blocking(host, False)
        os.set_blocking(instrument, False)
        deadline = time.monotonic() + timeout
        poll = _seal(b"\x01R" + name.encode("ascii"))
        request = _transfer(host, instrument, poll, fragment, deadline)
        reply = _instrument(request)
        if fault == "silent":
            _read(host, 1, deadline)
            raise ValueError("unexpected data from silent peer")
        if fault == "crc":
            reply = reply[:-1] + bytes([reply[-1] ^ 1])
        if fault == "disconnect":
            _transfer(instrument, host, reply[:-2], fragment, deadline)
            os.close(instrument)
            instrument = None
            _read(host, 2, deadline)
            raise ValueError("unexpected data after disconnect")
        data = _unseal(_transfer(instrument, host, reply, fragment, deadline))
        if (len(data) < 6 or data[:2] != b"\x01r" or
                struct.unpack_from(">I", data, 2)[0] != len(data) - 6):
            raise ValueError("invalid serial reply")
        return data[6:]
    finally:
        os.close(host)
        if instrument is not None:
            os.close(instrument)


def transmit_serial(port, name, fragment=7, timeout=2.0, *, fault=None):
    """Poll the PTY peer, forward one unchanged payload, return its bytes."""
    if not isinstance(port, int) or not 1 <= port <= 65535:
        raise ValueError("invalid TCP port")
    frame = serial_frame(name, fragment, timeout, fault=fault)
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.sendall(frame)
        # Closing this one-shot connection gives G04 its mid-body EOF.
    return frame


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cases", choices=CASES, nargs="+")
    parser.add_argument("--port", type=int, default=45454)
    parser.add_argument("--fragment", type=int, default=7)
    parser.add_argument("--timeout", type=float, default=2.0)
    parser.add_argument("--fault", choices=("crc", "silent", "disconnect"))
    args = parser.parse_args()
    try:
        for case in args.cases:
            raw = transmit_serial(args.port, case, args.fragment, args.timeout, fault=args.fault)
            print(f"{case}  PTY 115200 8N1  {len(raw)} bytes  127.0.0.1:{args.port}")
    except (OSError, EOFError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
