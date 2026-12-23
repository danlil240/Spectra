"""Unix domain sockets on Windows, which Python's ``socket`` module does not offer there.

Windows has them since 10 1803.  The connect goes through Winsock; everything
after it works with the usual socket object.
"""

import contextlib
import ctypes
import os
import socket
from ctypes import wintypes

# Windows knows these accounts by the same name everywhere: the system and the
# administrators, who own what an elevated process makes.
_TRUSTED_OWNERS = ("S-1-5-18", "S-1-5-32-544")
_MAX_SOCKET_PATH = 107


_winmm = None


@contextlib.contextmanager
def fine_clock():
    """Let waits inside end within a millisecond: Windows ends them at its next
    clock tick, 15.6 ms apart, unless the program asks for a finer clock."""
    global _winmm
    if _winmm is None:
        _winmm = ctypes.WinDLL("winmm")
    _winmm.timeBeginPeriod(1)
    try:
        yield
    finally:
        _winmm.timeEndPeriod(1)


def connect(sock: socket.socket, path: str) -> None:
    """Connect *sock* to the Unix domain socket at *path*."""
    name = path.encode("utf-8")
    if len(name) > _MAX_SOCKET_PATH:
        raise OSError(
            f"socket path is too long ({len(name)} bytes, limit {_MAX_SOCKET_PATH}): {path}"
        )
    owner = file_owner(path)
    if owner != current_account() and owner not in _TRUSTED_OWNERS:
        # Others may be able to put a socket where clients look for one.
        raise PermissionError(f"the socket belongs to another account ({owner}): {path}")

    class SockaddrUn(ctypes.Structure):
        _fields_ = [("family", ctypes.c_ushort), ("path", ctypes.c_char * 108)]

    winsock = ctypes.WinDLL("ws2_32")
    winsock.connect.argtypes = [ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
    address = SockaddrUn(1, name)
    if winsock.connect(sock.fileno(), ctypes.byref(address), ctypes.sizeof(address)) != 0:
        code = winsock.WSAGetLastError()
        raise OSError(None, ctypes.FormatError(code), path, code)


def file_owner(path: str) -> str:
    """The security identifier (SID) of the account that owns the file or socket at *path*."""
    kernel, advapi = _dlls()
    # The file itself, also when it is a socket or a link: read its access list
    # (READ_CONTROL), share everything, OPEN_EXISTING, BACKUP_SEMANTICS | OPEN_REPARSE_POINT.
    handle = kernel.CreateFileW(os.fspath(path), 0x20000, 7, None, 3, 0x02200000, None)
    if handle == wintypes.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    owner, descriptor = ctypes.c_void_p(), ctypes.c_void_p()
    try:
        error = advapi.GetSecurityInfo(
            handle, 1, 1, ctypes.byref(owner), None, None, None, ctypes.byref(descriptor)
        )
    finally:
        kernel.CloseHandle(handle)
    if error:
        raise ctypes.WinError(error)
    try:
        return _sid_text(owner)
    finally:
        kernel.LocalFree(descriptor)


def current_account() -> str:
    """The security identifier (SID) of the account this process runs as."""
    kernel, advapi = _dlls()
    token = wintypes.HANDLE()
    if not advapi.OpenProcessToken(kernel.GetCurrentProcess(), 8, ctypes.byref(token)):
        raise ctypes.WinError(ctypes.get_last_error())
    # A TOKEN_USER: the address of the SID, which follows it.
    user, size = (ctypes.c_void_p * 32)(), wintypes.DWORD()
    try:
        ok = advapi.GetTokenInformation(
            token, 1, user, ctypes.sizeof(user), ctypes.byref(size)
        )
    finally:
        kernel.CloseHandle(token)
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())
    return _sid_text(ctypes.c_void_p(user[0]))


def _sid_text(sid: ctypes.c_void_p) -> str:
    kernel, advapi = _dlls()
    text = ctypes.c_void_p()
    if not advapi.ConvertSidToStringSidW(sid, ctypes.byref(text)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return ctypes.wstring_at(text)
    finally:
        kernel.LocalFree(text)


def _dlls():
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    advapi = ctypes.WinDLL("advapi32", use_last_error=True)
    handle, dword, pointer = wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p
    kernel.CreateFileW.argtypes = [
        wintypes.LPCWSTR, dword, dword, pointer, dword, dword, handle
    ]
    kernel.CreateFileW.restype = handle
    kernel.CloseHandle.argtypes = [handle]
    kernel.GetCurrentProcess.restype = handle
    kernel.LocalFree.argtypes = [pointer]
    kernel.LocalFree.restype = pointer
    advapi.GetSecurityInfo.argtypes = [handle, ctypes.c_int, dword] + [pointer] * 5
    advapi.GetSecurityInfo.restype = dword
    advapi.OpenProcessToken.argtypes = [handle, dword, pointer]
    advapi.GetTokenInformation.argtypes = [handle, ctypes.c_int, pointer, dword, pointer]
    advapi.ConvertSidToStringSidW.argtypes = [pointer, pointer]
    return kernel, advapi
