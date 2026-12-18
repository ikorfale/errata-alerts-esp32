"""Bridge one real-time host client connection through TLS for 30 seconds."""

import socket
import ssl
import subprocess
import sys
import time
from pathlib import Path

HOST = "api.errata.page"
header = Path("errata_alerts_esp32/RootCA.h").read_text()
pem = header.split('R"PEM(')[1].split(')PEM"')[0]
tls = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
tls.load_verify_locations(cadata=pem)

with socket.create_server(("127.0.0.1", 0)) as listener:
    listener.settimeout(5)
    command = [sys.argv[1], str(listener.getsockname()[1]), "--realtime"]
    with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as client:
        try:
            local, _ = listener.accept()
            with local, socket.create_connection((HOST, 443), timeout=10) as tcp, \
                    tls.wrap_socket(tcp, server_hostname=HOST) as remote:
                local.settimeout(5)
                request = b""
                while not request.endswith(b"\r\n\r\n"):
                    part = local.recv(4096)
                    if not part:
                        raise RuntimeError("client closed before request")
                    request += part
                print(request.splitlines()[0].decode(), remote.version())
                start = time.monotonic()
                remote.sendall(request)
                while (remaining := 30 - (time.monotonic() - start)) > 0:
                    remote.settimeout(remaining)
                    try:
                        data = remote.recv(4096)
                    except socket.timeout:
                        break
                    if not data:
                        raise RuntimeError("server closed early")
                    local.sendall(data)
                    print(f"{time.monotonic() - start:.1f}s  {len(data)} bytes")
        finally:
            client.terminate()
            output, _ = client.communicate()
            print(output, end="")

if not any(line.startswith("state ") for line in output.splitlines()) or "error " in output:
    sys.exit("Expected a valid state event and no errors")
print("PASS (one connection, 30 seconds)")
