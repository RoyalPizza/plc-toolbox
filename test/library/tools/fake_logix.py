"""Fake Logix processors for testing the trend tool without hardware.

    python -I fake_logix.py [seconds]      runs until Ctrl+C, or for that long

Each listens on its own loopback address, TCP 44818. Written from docs/protocol-ethernet-ip.md,
so it proves the driver matches our reading of the protocol, not that a real PLC agrees.

    127.0.0.21  healthy: Counter (DINT), Temperature (REAL), Speed (INT), Running (BOOL),
                Locked (DINT, refuses writes), and FILLER_TAGS more to make browsing take
                several full-size replies
    127.0.0.22  accepts the connection, then never answers
    127.0.0.23  like .21, but refuses a Large Forward Open
    127.0.0.24  like .21, but goes silent QUIET_AFTER requests into each connection, and holds
                abandoned connections as a real processor does
"""

import math
import socket
import struct
import sys
import threading
import time

PORT = 44818
FILLER_TAGS = 600
QUIET_AFTER = 20
BOOL, INT, DINT, REAL = 0xC1, 0xC3, 0xC4, 0xCA
FORMATS = {BOOL: "<B", INT: "<h", DINT: "<i", REAL: "<f"}

# 212 characters: a program-scope path through nested structures.
LONG_TAG = "Program:" + ".".join(f"Structure_Member_With_A_Long_Name_{i:06d}" for i in range(5))

lock = threading.Lock()
written = {}
held = {}  # address -> set of (connection serial, vendor, originator serial)


def tag_value(name):
    now = time.time()
    if name in written:
        return written[name]
    live = {
        "Counter": (DINT, int(now * 10) % 100000),
        "Temperature": (REAL, 50.0 + 20.0 * math.sin(now)),
        "Speed": (INT, int(1000 + 500 * math.sin(now / 3))),
        "Running": (BOOL, int(now) % 2),
        "Locked": (DINT, 7),
        LONG_TAG: (DINT, 1234),
    }
    if name in live:
        return live[name]
    if name.startswith("Filler_Tag_Number_"):
        return DINT, 1
    return None


ALL_TAGS = ["Counter", "Temperature", "Speed", "Running", "Locked"] + [
    f"Filler_Tag_Number_{i:04d}" for i in range(FILLER_TAGS)
]


def symbol_name(path):
    if len(path) < 2 or path[0] != 0x91:
        return None
    names = []
    at = 0
    while at + 2 <= len(path) and path[at] == 0x91:
        size = path[at + 1]
        names.append(path[at + 2 : at + 2 + size].decode("ascii"))
        at += 2 + size + size % 2
    return ".".join(names)


def reply(service, status=0, data=b"", extended=None):
    extra = b"" if extended is None else struct.pack("<H", extended)
    return struct.pack("<BBBB", service | 0x80, 0, status, len(extra) // 2) + extra + data


def answer(request, size):
    service, words = request[0], request[1]
    path = request[2 : 2 + words * 2]
    body = request[2 + words * 2 :]

    if service == 0x0A:  # Multiple Service Packet
        count = struct.unpack_from("<H", body)[0]
        offsets = list(struct.unpack_from(f"<{count}H", body, 2)) + [len(body)]
        parts = [answer(body[offsets[i] : offsets[i + 1]], size) for i in range(count)]
        at = 2 + 2 * count
        table = b""
        for part in parts:
            table += struct.pack("<H", at)
            at += len(part)
        failed = any(part[2] for part in parts)
        data = struct.pack("<H", count) + table + b"".join(parts)
        return reply(service, 0x1E if failed else 0, data)

    if service == 0x4C:  # Read Tag
        found = tag_value(symbol_name(path))
        if found is None:
            return reply(service, 0x04)
        kind, value = found
        return reply(service, 0, struct.pack("<H", kind) + struct.pack(FORMATS[kind], value))

    if service == 0x4D:  # Write Tag
        name = symbol_name(path)
        found = tag_value(name)
        kind = struct.unpack_from("<H", body)[0]
        if found is None:
            return reply(service, 0x04)
        if name == "Locked":
            return reply(service, 0x0F)
        if kind != found[0]:
            return reply(service, 0xFF, extended=0x2107)
        written[name] = (kind, struct.unpack_from(FORMATS[kind], body, 4)[0])
        return reply(service)

    if service == 0x55:  # Get Instance Attribute List on the Symbol object
        start = struct.unpack_from("<H", path, 4)[0]
        data = b""
        for i in range(max(start - 1, 0), len(ALL_TAGS)):
            name = ALL_TAGS[i].encode("ascii")
            entry = struct.pack("<IH", i + 1, len(name)) + name
            entry += struct.pack("<H", tag_value(ALL_TAGS[i])[0])
            if len(data) + len(entry) > size - 6:  # fill the connection, as a PLC does
                return reply(service, 0x06, data)
            data += entry
        return reply(service, 0, data)

    return reply(service, 0x08)


def forward_open(address, request):
    service = request[0]
    large = service == 0x5B
    if large and address.endswith(".23"):
        return reply(service, 0x08), 0, None
    _, to_id, serial, vendor, originator = struct.unpack_from("<IIHHI", request, 8)
    triad = (serial, vendor, originator)
    parameters = struct.unpack_from("<I" if large else "<H", request, 32)[0]
    size = parameters & (0xFFFF if large else 0x1FF)
    with lock:
        if triad in held.setdefault(address, set()):
            return reply(service, 0x01, extended=0x0100), 0, None
        held[address].add(triad)
    data = struct.pack("<IIHHIIIBB", 0x1234, to_id, serial, vendor, originator, 1000000, 1000000, 0, 0)
    return reply(service, 0, data), size, triad


def receive(connection, count):
    data = b""
    while len(data) < count:
        part = connection.recv(count - len(data))
        if not part:
            return None
        data += part
    return data


def serve(connection, address):
    size = 500
    requests = 0
    connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    while True:
        header = receive(connection, 24)
        if header is None:
            return
        command, length = struct.unpack_from("<HH", header)
        body = receive(connection, length) if length else b""
        if address.endswith(".22") or command == 0x0000:
            continue
        if command == 0x0065:
            send(connection, command, 0x77, body)
        elif command == 0x0066:
            return
        elif command == 0x006F:
            request = body[16:]
            if request[0] == 0x4E:
                serial, vendor, originator = struct.unpack_from("<HHI", request, 8)
                with lock:
                    held.setdefault(address, set()).discard((serial, vendor, originator))
                answered = reply(0x4E, 0, struct.pack("<HHIBB", serial, vendor, originator, 0, 0))
            else:
                answered, granted, _ = forward_open(address, request)
                size = granted or size
            items = struct.pack("<IHHHHHH", 0, 0, 2, 0, 0, 0xB2, len(answered))
            send(connection, command, 0x77, items + answered)
        elif command == 0x0070:
            requests += 1
            if address.endswith(".24") and requests > QUIET_AFTER:
                continue
            sequence = body[20:22]
            answered = answer(body[22:], size)
            items = struct.pack("<IHHHHI", 0, 0, 2, 0xA1, 4, 0x99)
            items += struct.pack("<HH", 0xB1, len(answered) + 2) + sequence
            send(connection, command, 0x77, items + answered)


def send(connection, command, session, body):
    connection.sendall(struct.pack("<HHII8sI", command, len(body), session, 0, b"", 0) + body)


def serve_quietly(connection, address):
    try:
        serve(connection, address)
    except OSError:
        pass  # the client hung up
    connection.close()


def listen(address):
    server = socket.create_server((address, PORT))
    while True:
        connection, _ = server.accept()
        threading.Thread(target=serve_quietly, args=(connection, address), daemon=True).start()


def main():
    for last in (21, 22, 23, 24):
        threading.Thread(target=listen, args=(f"127.0.0.{last}",), daemon=True).start()
    print("fake processors on 127.0.0.21 to 127.0.0.24", flush=True)
    time.sleep(float(sys.argv[1]) if len(sys.argv) > 1 else 1e8)


if __name__ == "__main__":
    main()
