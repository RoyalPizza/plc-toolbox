"""Stress devices for enip-scan: many healthy fakes plus hostile ones, all on loopback.

    python -I tools/stress_devices.py [--many N] [--seed S]          runs until Ctrl+C
    python -I tools/stress_devices.py --many N --print > stress.ini   devices.ini for them

--many N healthy AENTRs (14 modules each) on 127.0.1.1, 127.0.1.2, ... (default 200).
The hostile devices, on 127.0.3.x (each also answers ListIdentity the same way):

    .1  garbage     answers every request with random bytes
    .2  huge        a reply header that says 65535 bytes follow, then a few, then nothing
    .3  hang        accepts the connection and never answers
    .4  drip        correct replies, one byte every 150 ms
    .5  slam        accepts and closes at once
    .6  mutate      correct replies with 1 to 4 random bytes changed
    .7  short       CIP replies cut short at a random length (lengths stay consistent)
    .8  wrong       replies for another session and another sender context
    .9  flood       a correct reply followed by 256 KB of junk
    .10 bad-cip     valid framing, CIP with absurd sizes: extended status count 255, string
                    lengths past the end, item counts of 65535
    .11 slow        correct replies after 700 ms each (just under the default timeout)
    .12 random-cip  valid framing, a random CIP body of 0 to 600 bytes

Nothing here is a real device; it is all made up for testing.
"""

import os
import random
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fake_aentr as fake  # noqa: E402

HOSTILE = [
    "garbage", "huge", "hang", "drip", "slam", "mutate", "short", "wrong", "flood",
    "bad-cip", "slow", "random-cip",
]


def healthy_device(ip, serial):
    base = fake.make_devices()[0]
    device = dict(base)
    device["ip"] = ip
    device["identity"] = fake.identity_bytes(1, 12, 196, 7, 14, 0x0065, serial,
                                             "1734-AENTR/C Ethernet Adapter")
    device["ports"] = [dict(p) for p in base["ports"]]
    return device


def read_request(connection):
    header = fake.receive_exact(connection, 24)
    if header is None:
        return None
    command, length, handle, _, context, _ = struct.unpack("<HHII8sI", header)
    payload = fake.receive_exact(connection, length) if length else b""
    if payload is None:
        return None
    return command, handle, context, payload


def cip_request(payload):
    count = struct.unpack_from("<H", payload, 6)[0]
    at = 8
    for _ in range(count):
        item_type, item_length = struct.unpack_from("<HH", payload, at)
        if item_type == 0x00B2:
            return payload[at + 4:at + 4 + item_length]
        at += 4 + item_length
    return b""


def rr_reply(cip):
    out = struct.pack("<IHH", 0, 0, 2) + struct.pack("<HH", 0, 0)
    return out + struct.pack("<HH", 0x00B2, len(cip)) + cip


def bad_cip(request, rng):
    service = (request[0] | 0x80) if request else 0x8E
    choice = rng.randrange(4)
    if choice == 0:
        return bytes([service, 0, 0x01, 255]) + b"\x01\x02"  # 255 extended words, 1 given
    if choice == 1:
        return bytes([service, 0, 0, 0]) + struct.pack("<H", 60000) + b"abc"  # string length
    if choice == 2:
        return bytes([service, 0, 0, 0]) + struct.pack("<H", 65535) + b"\x00" * 6  # counts
    return bytes([service, 0, 0, 0]) + bytes([250]) + b"short"  # short string length


def serve_hostile(device, mode, connection, session_number, rng):
    with connection:
        if mode == "slam":
            connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            return
        session = 0
        while True:
            request = read_request(connection)
            if request is None:
                return
            command, handle, context, payload = request
            if mode == "hang":
                continue
            if mode == "garbage":
                connection.sendall(rng.randbytes(rng.randrange(1, 200)))
                continue
            if command == fake.REGISTER_SESSION:
                session = session_number
                answer = fake.encapsulation(command, session, context, payload)
            elif command == fake.UNREGISTER_SESSION:
                return
            elif command == fake.SEND_RR_DATA:
                request_cip = cip_request(payload)
                if mode == "bad-cip":
                    cip = bad_cip(request_cip, rng)
                elif mode == "random-cip":
                    cip = rng.randbytes(rng.randrange(0, 600))
                else:
                    cip = fake.answer(device, request_cip)
                if mode == "short" and len(cip) > 1:
                    cip = cip[:rng.randrange(0, len(cip))]
                answer = fake.encapsulation(command, session, context, rr_reply(cip))
            else:
                answer = fake.encapsulation(command, handle, context, b"", 0x0001)

            if mode == "huge":
                answer = struct.pack("<HHII8sI", command, 65535, session, 0, context, 0) + b"xx"
            elif mode == "mutate":
                data = bytearray(answer)
                for _ in range(rng.randrange(1, 5)):
                    data[rng.randrange(len(data))] = rng.randrange(256)
                answer = bytes(data)
            elif mode == "wrong":
                answer = struct.pack("<HHII8sI", command, len(answer) - 24, session + 7, 0,
                                     b"wrongctx", 0) + answer[24:]
            elif mode == "flood":
                answer += rng.randbytes(256 * 1024)
            elif mode == "slow":
                time.sleep(0.7)

            if mode == "drip":
                for byte in answer:
                    connection.sendall(bytes([byte]))
                    time.sleep(0.15)
            else:
                connection.sendall(answer)


def serve_tcp(device, mode, seed):
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.bind((device["ip"], fake.PORT))
    listener.listen(64)
    session_number = 0x2000
    count = 0
    while True:
        connection, _ = listener.accept()
        session_number += 1
        count += 1
        rng = random.Random(seed * 1000003 + count)
        if mode is None:
            target, args = fake.serve_client, (device, connection, session_number)
        else:
            target, args = serve_hostile, (device, mode, connection, session_number, rng)
        threading.Thread(target=target, args=args, daemon=True).start()


def serve_udp(device, mode, seed):
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((device["ip"], fake.PORT))
    rng = random.Random(seed)
    sockaddr = struct.pack(">hHI8x", socket.AF_INET, fake.PORT, fake.ip_number(device["ip"]))
    item = struct.pack("<H", 1) + sockaddr + device["identity"] + bytes([3])
    good = struct.pack("<HHH", 1, 0x000C, len(item)) + item
    while True:
        data, sender = udp.recvfrom(1500)
        if len(data) < 24 or struct.unpack_from("<H", data, 0)[0] != fake.LIST_IDENTITY:
            continue
        context = data[12:20]
        if mode in (None, "slow", "drip", "hang", "slam"):
            udp.sendto(fake.encapsulation(fake.LIST_IDENTITY, 0, context, good), sender)
        elif mode == "garbage" or mode == "random-cip":
            udp.sendto(rng.randbytes(rng.randrange(1, 600)), sender)
        elif mode == "huge" or mode == "bad-cip":
            bad = struct.pack("<HHH", 65535, 0x000C, 65000) + item[:10]
            udp.sendto(fake.encapsulation(fake.LIST_IDENTITY, 0, context, bad), sender)
        elif mode == "mutate" or mode == "short":
            reply = bytearray(fake.encapsulation(fake.LIST_IDENTITY, 0, context, good))
            if mode == "short":
                reply = reply[:rng.randrange(1, len(reply))]
            else:
                for _ in range(rng.randrange(1, 5)):
                    reply[rng.randrange(len(reply))] = rng.randrange(256)
            udp.sendto(bytes(reply), sender)
        elif mode == "flood":
            for _ in range(50):
                udp.sendto(fake.encapsulation(fake.LIST_IDENTITY, 0, context, good), sender)
        elif mode == "wrong":
            udp.sendto(fake.encapsulation(fake.LIST_IDENTITY, 0, b"wrongctx", good), sender)


def healthy_ip(index):
    return f"127.0.{1 + index // 250}.{1 + index % 250}"


def main():
    many = 200
    seed = 1
    args = sys.argv[1:]
    if "--many" in args:
        many = int(args[args.index("--many") + 1])
    if "--seed" in args:
        seed = int(args[args.index("--seed") + 1])
    if many > 500:
        raise SystemExit("--many: up to 500")

    if "--print" in args:
        print("[settings]\ntimeout_ms = 800\nslot_timeout_ms = 500\nthreads = 8\n"
              "read_modules = yes\ntrace = no\nfind_range = 127.0.3.1-127.0.3.20")
        for i, mode in enumerate(HOSTILE):
            print(f"\n[device]\nname = HOSTILE_{mode.upper().replace('-', '_')}\n"
                  f"ip = 127.0.3.{i + 1}\nslots = 14")
        for i in range(many):
            print(f"\n[device]\nname = STRESS_RACK_{i + 1:03d}\nip = {healthy_ip(i)}\nslots = 14")
        return

    for i in range(many):
        device = healthy_device(healthy_ip(i), 0xC1000000 + i)
        threading.Thread(target=serve_tcp, args=(device, None, seed), daemon=True).start()
        threading.Thread(target=serve_udp, args=(device, None, seed), daemon=True).start()
    for i, mode in enumerate(HOSTILE):
        device = healthy_device(f"127.0.3.{i + 1}", 0xBAD00000 + i)
        threading.Thread(target=serve_tcp, args=(device, mode, seed + i), daemon=True).start()
        threading.Thread(target=serve_udp, args=(device, mode, seed + i), daemon=True).start()
    print(f"{many} healthy fakes from 127.0.1.1, {len(HOSTILE)} hostile on 127.0.3.1-"
          f"{len(HOSTILE)}. Ctrl+C stops.", flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
