"""Fake EtherNet/IP devices for testing enip-scan without the plant network.

Each fake device listens on its own loopback address (127.0.0.x), TCP and UDP port 44818, and
answers the CIP requests enip-scan sends: Identity (Get_Attributes_All), Ethernet Link, DLR and
Connection Manager attributes (Get_Attribute_Single), Unconnected_Send through the backplane to
a rack slot, and ListIdentity over UDP.

    python -I tools/fake_aentr.py            runs until Ctrl+C
    python -I tools/fake_aentr.py --print    prints a devices.ini for the fakes and exits

The fakes:
    127.0.0.2  healthy AENTR, 14 modules, ring normal
    127.0.0.3  AENTR with slot 5 not answering, thousands of open rejects, faulted connection,
               and safety faults: slot 4 test output 1 overload, slot 6 Pt02 discrepancy,
               slot 9 Pt00 short circuit
    127.0.0.4  AENTR in ring fault, FCS and alignment errors on port 2, half duplex port 1
    127.0.0.5  nothing listens (a device that doesn't answer)
    127.0.0.6  a drive: one port, no DLR object, no Connection Manager counters, no backplane
    127.0.0.7  an 843ES safety encoder in the ring, FCS errors on port 2
    127.0.0.8  a healthy AENTR that ignores the first session it is asked for (a slow first
               contact), and answers from the second on; it refuses port counter resets

Get_And_Clear (0x4C) on the Ethernet Link counters returns them and sets them to zero, as an
adapter's would.
"""

import socket
import struct
import sys
import threading

PORT = 44818
REGISTER_SESSION = 0x0065
UNREGISTER_SESSION = 0x0066
SEND_RR_DATA = 0x006F
LIST_IDENTITY = 0x0063

SUCCESS = 0x00
CONNECTION_FAILURE = 0x01
PATH_DESTINATION_UNKNOWN = 0x05
SERVICE_NOT_SUPPORTED = 0x08
ATTRIBUTE_NOT_SUPPORTED = 0x14
OBJECT_DOES_NOT_EXIST = 0x16

GET_ATTRIBUTES_ALL = 0x01
GET_ATTRIBUTE_SINGLE = 0x0E
GET_AND_CLEAR = 0x4C
SET_ATTRIBUTE_SINGLE = 0x10
ATTRIBUTE_NOT_SETTABLE = 0x0E
INVALID_ATTRIBUTE_VALUE = 0x09
UNCONNECTED_SEND = 0x52

SUPERVISOR_IP = 0  # a switch as supervisor may report no IP
SUPERVISOR_MAC = bytes.fromhex("020000AA0001")


def ip_number(text):
    a, b, c, d = (int(part) for part in text.split("."))
    return (a << 24) | (b << 16) | (c << 8) | d


def short_string(text):
    data = text.encode("ascii")
    return bytes([len(data)]) + data


def identity_bytes(vendor, device_type, product_code, major, minor, status, serial, name):
    return struct.pack("<HHHBBHI", vendor, device_type, product_code, major, minor, status,
                       serial) + short_string(name)


# POINT Guard diagnostic objects (1734-UM013 Tables 25-27) by product code:
# class -> (attribute, points).
SAFETY_OBJECTS = {
    15: {0x3D: (0x6E, 8), 0x09: (0x76, 4)},
    16: {0x3B: (0x6E, 8)},
}


def module(name, code, serial, status=0x0065, faults=None, device_type=7):
    """faults: {(class, instance): code} for safety modules; every other point reads 0."""
    return {"identity": identity_bytes(1, device_type, code, 3, 11, status, serial, name),
            "code": code if device_type == 35 else None,
            "faults": faults or {}}


def safety_module(code, serial, faults=None):
    """A POINT Guard module: type 35, code 15 IB8S or 16 OB8S (1734-UM013 p.98). The IB8S name is
    what a real one reports; the OB8S has no catalog number, to test finding it by type and code."""
    name = {15: "A-B 1734-IB8S 8 In", 16: "8 Point Safety Output"}[code]
    return module(name, code, serial, faults=faults, device_type=35)


def safety_point(slot_module, class_id, instance, attribute):
    """A safety module point's fault cause byte, or a CIP error status number."""
    for code, objects in SAFETY_OBJECTS.items():
        if slot_module["code"] != code:
            continue
        if class_id not in objects:
            return PATH_DESTINATION_UNKNOWN
        expected_attribute, points = objects[class_id]
        if attribute != expected_attribute:
            return ATTRIBUTE_NOT_SUPPORTED
        if instance < 1 or instance > points:
            return OBJECT_DOES_NOT_EXIST
        return bytes([slot_module["faults"].get((class_id, instance), 0)])
    return PATH_DESTINATION_UNKNOWN


def port(speed=100, flags=0x0F, mac="5C88160AA001", label="Port 1", interface=None, media=None):
    return {
        "speed": speed,
        "flags": flags,  # link up, full duplex, auto-negotiation done
        "mac": bytes.fromhex(mac),
        "label": label,
        "interface": interface or [0] * 11,
        "media": media or [0] * 12,
    }


def rack_mixed():
    slots = [module("1734-IB8 8 PT 24VDC SINK IN", 0x0A, 0x100 + i) for i in range(2)]
    slots.append(module("1734-OB8E 8 PT 24VDC SOURCE OUT", 0x0B, 0x200))
    slots += [safety_module(15, 0x300 + i) for i in range(3)]
    slots += [safety_module(16, 0x400 + i) for i in range(8)]
    return slots


def make_devices():
    healthy = {
        "ip": "127.0.0.2",
        "identity": identity_bytes(1, 12, 196, 7, 14, 0x0065, 0xC0FFEE02, "1734-AENTR/C Ethernet Adapter"),
        "ports": [
            port(mac="5C88160AA002", label="Port 1",
                 interface=[9100000, 42671, 0, 0, 0, 114, 15200000, 112854, 1, 0, 0]),
            port(mac="5C88160AA003", label="Port 2",
                 interface=[8800000, 40100, 12, 0, 0, 0, 14900000, 110000, 3, 0, 0]),
        ],
        "dlr": {1: 1, 2: 0, 3: 2, 12: 0x00000082},
        "connections": [38, 0, 0, 0, 18, 0, 0, 0],
        "cpu": 431,
        "slots": rack_mixed(),
    }
    faulted_rack = rack_mixed()
    faulted_rack[4] = None  # slot 5 doesn't answer through the backplane
    # Safety faults: slot 4 IB8S test output 1 overloaded, slot 6 IB8S Pt02 discrepancy,
    # slot 9 OB8S Pt00 short circuit.
    faulted_rack[3] = safety_module(15, 0x300, faults={(0x09, 2): 2})
    faulted_rack[5] = safety_module(15, 0x302, faults={(0x3D, 3): 4})
    faulted_rack[8] = safety_module(16, 0x402, faults={(0x3B, 1): 3})
    bad_card = {
        "ip": "127.0.0.3",
        "identity": identity_bytes(1, 12, 196, 7, 14, 0x0025, 0xC0FFEE03, "1734-AENTR/C Ethernet Adapter"),
        "ports": [port(mac="5C88160AB002", label="Port 1"),
                  port(mac="5C88160AB003", label="Port 2")],
        "dlr": {1: 1, 2: 0, 3: 2, 12: 0x00000082},
        "connections": [12000, 0, 0, 11950, 12, 0, 0, 0],
        "cpu": 406,
        "slots": faulted_rack,
    }
    bad_cable = {
        "ip": "127.0.0.4",
        "identity": identity_bytes(1, 12, 196, 7, 14, 0x0065, 0xC0FFEE04, "1734-AENTR/C Ethernet Adapter"),
        "ports": [port(flags=0x0F & ~0x02, mac="5C88160AC002", label="Port 1"),
                  port(mac="5C88160AC003", label="Port 2",
                       media=[17, 1532, 0, 0, 0, 0, 2, 0, 0, 0, 0, 4])],
        "dlr": {1: 1, 2: 1, 3: 2, 12: 0x00000082},
        "connections": [52, 0, 0, 0, 40, 0, 0, 9],
        "cpu": 388,
        "slots": rack_mixed()[:4],
    }
    drive = {
        "ip": "127.0.0.6",
        "identity": identity_bytes(46, 2, 701, 1, 48, 0x0064, 0xAB000006, "ACS880"),
        "ports": [port(mac="00034B000006", label="")],
        "dlr": None,
        "connections": None,
        "cpu": None,
        "slots": None,
    }
    encoder = {
        "ip": "127.0.0.7",
        "identity": identity_bytes(1, 0x22, 20, 1, 1, 0x0065, 0xD011C388, "Safety Encoder 843ES"),
        "ports": [port(mac="5C88160AD002", label="Port 1"),
                  port(mac="5C88160AD003", label="Port 2", media=[3, 241, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])],
        "dlr": {1: 1, 2: 0, 3: 2, 12: 0x00000082},
        "connections": [2, 0, 0, 0, 0, 0, 0, 0],
        "cpu": None,
        "slots": None,
    }
    slow_first = dict(healthy, ip="127.0.0.8", ignore_sessions=1, refuse_clear=True,
                      identity=identity_bytes(1, 12, 196, 7, 14, 0x0065, 0xC0FFEE08,
                                              "1734-AENTR/C Ethernet Adapter"))
    return [healthy, bad_card, bad_cable, drive, encoder, slow_first]


def reply(service, status, data=b"", extended=()):
    header = bytes([service | 0x80, 0, status, len(extended)])
    return header + b"".join(struct.pack("<H", word) for word in extended) + data


def parse_path(data):
    """Logical segments into (class, instance, attribute); None for parts not present."""
    found = {"class": None, "instance": None, "attribute": None}
    names = {0: "class", 1: "instance", 4: "attribute"}
    i = 0
    while i < len(data):
        segment = data[i]
        if segment & 0xE0 != 0x20:
            return None
        kind = names.get((segment >> 2) & 0x07)
        size = segment & 0x03
        if kind is None:
            return None
        if size == 0:
            found[kind] = data[i + 1]
            i += 2
        elif size == 1:
            found[kind] = struct.unpack_from("<H", data, i + 2)[0]
            i += 4
        elif size == 2:
            found[kind] = struct.unpack_from("<I", data, i + 2)[0]
            i += 6
        else:
            return None
    return found


def attribute_value(device, class_id, instance, attribute):
    """Bytes of an attribute, or a CIP error status number."""
    if class_id == 0xF6:
        ports = device["ports"]
        if instance == 0:
            return struct.pack("<H", len(ports)) if attribute in (2, 3) else ATTRIBUTE_NOT_SUPPORTED
        if instance > len(ports):
            return OBJECT_DOES_NOT_EXIST
        p = ports[instance - 1]
        values = {
            1: struct.pack("<I", p["speed"]),
            2: struct.pack("<I", p["flags"]),
            3: p["mac"],
            4: struct.pack("<11I", *p["interface"]),
            5: struct.pack("<12I", *p["media"]),
        }
        if p["label"]:
            values[10] = short_string(p["label"])
        return values.get(attribute, ATTRIBUTE_NOT_SUPPORTED)
    if class_id == 0x47:
        dlr = device["dlr"]
        if dlr is None:
            return PATH_DESTINATION_UNKNOWN
        if instance != 1:
            return OBJECT_DOES_NOT_EXIST
        if attribute in (1, 2, 3):
            return bytes([dlr[attribute]])
        if attribute == 10:
            return struct.pack("<I", SUPERVISOR_IP) + SUPERVISOR_MAC
        if attribute == 12:
            return struct.pack("<I", dlr[12])
        return ATTRIBUTE_NOT_SUPPORTED  # ring node: no fault count or last active nodes
    if class_id == 0x06:
        if device["connections"] is None:
            return SERVICE_NOT_SUPPORTED
        if instance != 1:
            return OBJECT_DOES_NOT_EXIST
        if 1 <= attribute <= 8:
            return struct.pack("<H", device["connections"][attribute - 1])
        if attribute == 11 and device["cpu"] is not None:
            return struct.pack("<H", device["cpu"])
        return ATTRIBUTE_NOT_SUPPORTED
    return PATH_DESTINATION_UNKNOWN


def answer(device, request):
    """A message router request in, a reply out."""
    service = request[0]
    words = request[1]
    path = parse_path(request[2:2 + words * 2])
    body = request[2 + words * 2:]
    if path is None:
        return reply(service, 0x04)

    if service == UNCONNECTED_SEND and path["class"] == 0x06:
        size = struct.unpack_from("<H", body, 2)[0]
        embedded = body[4:4 + size]
        route = body[4 + size + (size % 2):]
        route_words = route[0]
        port_segment, slot = route[2], route[3]
        if route_words != 1 or port_segment != 1:
            return reply(service, CONNECTION_FAILURE, extended=(0x0311,))
        slots = device["slots"]
        if slots is None:
            return reply(service, CONNECTION_FAILURE, extended=(0x0311,))
        if slot < 1 or slot > len(slots) or slots[slot - 1] is None:
            return reply(service, CONNECTION_FAILURE, extended=(0x0204,))
        if embedded[0] == GET_ATTRIBUTES_ALL:
            return reply(GET_ATTRIBUTES_ALL, SUCCESS, slots[slot - 1]["identity"])
        if embedded[0] == GET_ATTRIBUTE_SINGLE:
            inner = parse_path(embedded[2:2 + embedded[1] * 2])
            value = safety_point(slots[slot - 1], inner["class"], inner["instance"],
                                 inner["attribute"])
            if isinstance(value, int):
                return reply(GET_ATTRIBUTE_SINGLE, value)
            return reply(GET_ATTRIBUTE_SINGLE, SUCCESS, value)
        return reply(embedded[0], SERVICE_NOT_SUPPORTED)

    if service == GET_ATTRIBUTES_ALL:
        if path["class"] == 0x01 and path["instance"] == 1:
            return reply(service, SUCCESS, device["identity"])
        return reply(service, SERVICE_NOT_SUPPORTED)

    if service == GET_AND_CLEAR and device.get("refuse_clear"):
        return reply(service, SERVICE_NOT_SUPPORTED)
    # Connection counters: 127.0.0.4 only takes Get_And_Clear, 127.0.0.8 neither, the rest a zero.
    if path["class"] == 0x06 and path["attribute"] in range(1, 9) and device["connections"]:
        at = path["attribute"] - 1
        value = struct.pack("<H", device["connections"][at])
        if service == SET_ATTRIBUTE_SINGLE:
            if device["ip"] == "127.0.0.4" or device.get("refuse_clear"):
                return reply(service, ATTRIBUTE_NOT_SETTABLE)
            if body != bytes(2):
                return reply(service, INVALID_ATTRIBUTE_VALUE)
            device["connections"][at] = 0
            return reply(service, SUCCESS)
        if service == GET_AND_CLEAR and device["ip"] == "127.0.0.4":
            device["connections"][at] = 0
            return reply(service, SUCCESS, value)

    if service == GET_AND_CLEAR and path["class"] == 0xF6 and path["attribute"] in (4, 5):
        value = attribute_value(device, 0xF6, path["instance"], path["attribute"])
        if isinstance(value, int):
            return reply(service, value)
        key = "interface" if path["attribute"] == 4 else "media"
        counters = device["ports"][path["instance"] - 1][key]
        counters[:] = [0] * len(counters)
        return reply(service, SUCCESS, value)

    if service == GET_ATTRIBUTE_SINGLE:
        value = attribute_value(device, path["class"], path["instance"], path["attribute"])
        if isinstance(value, int):
            return reply(service, value)
        return reply(service, SUCCESS, value)

    return reply(service, SERVICE_NOT_SUPPORTED)


def encapsulation(command, session, context, payload, status=0):
    return struct.pack("<HHII8sI", command, len(payload), session, status, context, 0) + payload


def receive_exact(connection, count):
    data = b""
    while len(data) < count:
        chunk = connection.recv(count - len(data))
        if not chunk:
            return None
        data += chunk
    return data


def serve_client(device, connection, session_number):
    session = 0
    with connection:
        while True:
            header = receive_exact(connection, 24)
            if header is None:
                return
            command, length, handle, _, context, _ = struct.unpack("<HHII8sI", header)
            payload = receive_exact(connection, length) if length else b""
            if payload is None:
                return
            if command == REGISTER_SESSION and device.get("ignore_sessions", 0) > 0:
                device["ignore_sessions"] -= 1
                continue  # never answers this one; the client gives up and tries again
            if command == REGISTER_SESSION:
                session = session_number
                connection.sendall(encapsulation(command, session, context, payload))
            elif command == UNREGISTER_SESSION:
                return
            elif command == SEND_RR_DATA:
                if handle != session or session == 0:
                    connection.sendall(encapsulation(command, handle, context, b"", 0x0064))
                    continue
                count = struct.unpack_from("<H", payload, 6)[0]
                at = 8
                request = None
                for _ in range(count):
                    item_type, item_length = struct.unpack_from("<HH", payload, at)
                    if item_type == 0x00B2:
                        request = payload[at + 4:at + 4 + item_length]
                    at += 4 + item_length
                cip = answer(device, request)
                out = struct.pack("<IHH", 0, 0, 2) + struct.pack("<HH", 0, 0)
                out += struct.pack("<HH", 0x00B2, len(cip)) + cip
                connection.sendall(encapsulation(command, session, context, out))
            else:
                connection.sendall(encapsulation(command, handle, context, b"", 0x0001))


def serve_tcp(device):
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.bind((device["ip"], PORT))
    listener.listen(8)
    session_number = 0x1000
    while True:
        connection, _ = listener.accept()
        session_number += 1
        threading.Thread(target=serve_client, args=(device, connection, session_number),
                         daemon=True).start()


def serve_udp(device):
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((device["ip"], PORT))
    identity = device["identity"]
    # ListIdentity item: version, sockaddr (big-endian), then the identity fields and state.
    sockaddr = struct.pack(">hHI8x", socket.AF_INET, PORT, ip_number(device["ip"]))
    item = struct.pack("<H", 1) + sockaddr + identity + bytes([3])
    payload = struct.pack("<HHH", 1, 0x000C, len(item)) + item
    while True:
        data, sender = udp.recvfrom(1500)
        if len(data) >= 24 and struct.unpack_from("<H", data, 0)[0] == LIST_IDENTITY:
            context = data[12:20]
            udp.sendto(encapsulation(LIST_IDENTITY, 0, context, payload), sender)


def print_devices_ini():
    names = {
        "127.0.0.2": ("FAKE_RACK_HEALTHY", 14),
        "127.0.0.3": ("FAKE_RACK_BAD_CARD", 14),
        "127.0.0.4": ("FAKE_RACK_BAD_CABLE", 0),
        "127.0.0.5": ("FAKE_RACK_OFF", 0),
        "127.0.0.6": ("FAKE_DRIVE", 0),
        "127.0.0.7": ("FAKE_ENCODER", 0),
        "127.0.0.8": ("FAKE_RACK_SLOW_FIRST", 14),
    }
    print("[settings]\ntimeout_ms = 800\nslot_timeout_ms = 500\nthreads = 4\n"
          "read_modules = yes\ntrace = no\nfind_range = 127.0.0.1-8")
    for ip, (name, slots) in names.items():
        print(f"\n[device]\nname = {name}\nip = {ip}")
        if slots:
            print(f"slots = {slots}")


def main():
    if "--print" in sys.argv:
        print_devices_ini()
        return
    for device in make_devices():
        threading.Thread(target=serve_tcp, args=(device,), daemon=True).start()
        threading.Thread(target=serve_udp, args=(device,), daemon=True).start()
    print("fake devices on 127.0.0.2, .3, .4, .6, .7, .8 (port 44818); .5 is silent. "
          "Ctrl+C stops.",
          flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
