"""A listening Unix domain socket for tests, also on Windows."""

import ctypes
import socket
import sys


def unix_server(path) -> socket.socket:
    path = str(path)
    if sys.platform != "win32":
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(path)
    else:
        server = socket.socket(1, socket.SOCK_STREAM)   # Python has no socket.AF_UNIX there
        address = ctypes.create_string_buffer(b"\1\0" + path.encode("utf-8"), 110)
        winsock = ctypes.WinDLL("ws2_32")
        winsock.bind.argtypes = [ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
        assert winsock.bind(server.fileno(), address, 110) == 0, winsock.WSAGetLastError()
    server.listen(8)
    return server
