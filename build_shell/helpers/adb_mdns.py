#!/usr/bin/env python3
import fcntl
import socket
import struct
import sys
import time

MDNS_GROUP = ("224.0.0.251", 5353)
TYPE_A, TYPE_PTR, TYPE_SRV = 1, 12, 33
SIOCGIFADDR = 0x8915


def encode_name(name):
    return b"".join(bytes([len(label)]) + label.encode() for label in name.split(".")) + b"\0"


def query(name, record_type):
    return struct.pack(">6H", 0, 0, 1, 0, 0, 0) + encode_name(name) + struct.pack(">2H", record_type, 0x8001)


def read_name(data, offset):
    labels = []
    end = None
    while data[offset]:
        if data[offset] & 0xC0 == 0xC0:
            end = end or offset + 2
            offset = struct.unpack_from(">H", data, offset)[0] & 0x3FFF
            continue
        labels.append(data[offset + 1 : offset + 1 + data[offset]].decode(errors="replace"))
        offset += 1 + data[offset]
    return ".".join(labels), end or offset + 1


def records(data):
    counts = struct.unpack_from(">6H", data)
    offset = 12
    for _ in range(counts[2]):
        offset = read_name(data, offset)[1] + 4
    for _ in range(sum(counts[3:])):
        name, offset = read_name(data, offset)
        record_type, _, _, length = struct.unpack_from(">HHIH", data, offset)
        offset += 10
        yield name, record_type, data, offset, length
        offset += length


def interface_addresses():
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for _, name in socket.if_nameindex():
        try:
            packed = fcntl.ioctl(probe.fileno(), SIOCGIFADDR, struct.pack("256s", name.encode()[:15]))
        except OSError:
            continue
        address = socket.inet_ntoa(packed[20:24])
        if not address.startswith("127."):
            yield address


def open_socket(address):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(address))
    sock.bind((address, 0))
    sock.setblocking(False)
    return sock


def browse(service, seconds):
    sockets = [open_socket(address) for address in interface_addresses()]
    instances, targets, hosts = set(), {}, {}
    for sock in sockets:
        sock.sendto(query(service, TYPE_PTR), MDNS_GROUP)
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        for sock in sockets:
            try:
                data = sock.recv(9000)
            except BlockingIOError:
                continue
            for name, record_type, packet, offset, length in records(data):
                if record_type == TYPE_PTR and name == service:
                    instances.add(read_name(packet, offset)[0])
                elif record_type == TYPE_SRV:
                    port = struct.unpack_from(">H", packet, offset + 4)[0]
                    targets[name] = (read_name(packet, offset + 6)[0], port)
                elif record_type == TYPE_A and length == 4:
                    hosts[name] = socket.inet_ntoa(packet[offset : offset + 4])
        time.sleep(0.05)
    for instance in sorted(instances):
        if instance in targets and targets[instance][0] in hosts:
            target, port = targets[instance]
            print(f"{instance.removesuffix('.' + service)} {hosts[target]}:{port}")


browse(f"{sys.argv[1]}.local", float(sys.argv[2]) if len(sys.argv) > 2 else 2)
