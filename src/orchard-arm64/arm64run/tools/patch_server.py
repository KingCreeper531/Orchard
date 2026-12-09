# The PC's side of image_patch: serves an image patch to Orchard's macOS over TCP on the loopback
# (macOS reaches the PC's 127.0.0.1 as 10.0.2.2).
#
#   python patch_server.py <patch> [port, default 17481]
#
# A request is op (1 byte), offset (u64), length (u64); the reply is a little-endian i64 (bytes,
# or the size; -1 for an error), then for P that many bytes. Z: the patch's size. P: read it.
import os, socketserver, struct, sys, threading

PATCH = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 17481
MAX = 64 << 20

lock = threading.Lock()
patch = open(PATCH, 'rb')
patch_size = os.path.getsize(PATCH)


def recv_all(sock, n):
    buf = bytearray()
    while len(buf) < n:
        part = sock.recv(n - len(buf))
        if not part:
            raise ConnectionError('closed')
        buf += part
    return bytes(buf)


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        s = self.request
        print('connected', self.client_address, flush=True)
        try:
            while True:
                head = recv_all(s, 17)
                off, length = struct.unpack('<QQ', head[1:])
                data = b''
                if head[:1] == b'Z':
                    reply = patch_size
                elif head[:1] == b'P' and length <= MAX:
                    with lock:
                        patch.seek(off)
                        data = patch.read(length)
                    reply = len(data)
                else:
                    reply = -1
                s.sendall(struct.pack('<q', reply) + data)
        except (ConnectionError, OSError) as e:
            print('disconnected:', e, flush=True)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


print(f'serving {PATCH} ({patch_size} bytes) on 127.0.0.1:{PORT}', flush=True)
Server(('127.0.0.1', PORT), Handler).serve_forever()
