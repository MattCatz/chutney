# qmp.py SOCKET COMMAND...: send QMP commands (JSON, one per argument) to a
# running QEMU after the capabilities handshake.
import json
import socket
import sys

sock = socket.socket(socket.AF_UNIX)
sock.connect(sys.argv[1])
f = sock.makefile("rw")


def reply():
    while True:
        line = f.readline()
        if not line:
            sys.exit(f"{sys.argv[1]}: QEMU closed the connection")
        msg = json.loads(line)
        if "event" not in msg:
            return msg


reply()   # greeting
for cmd in ['{"execute": "qmp_capabilities"}'] + sys.argv[2:]:
    f.write(cmd + "\n")
    f.flush()
    r = reply()
    if "error" in r:
        sys.exit(f"{cmd}: {r['error']['desc']}")
