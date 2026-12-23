//! What std does not offer for Unix domain sockets on Windows.

use std::ffi::c_void;
use std::fs::{File, OpenOptions};
use std::io;
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::{AsRawHandle, AsRawSocket, FromRawHandle, OwnedHandle};
use std::path::Path;
use std::ptr;
use std::time::Duration;

type Handle = *mut c_void;
type Sid = *mut c_void;

const POLLIN: i16 = 0x300;

#[repr(C)]
struct PollFd {
    socket: usize,
    events: i16,
    revents: i16,
}

#[link(name = "advapi32")]
extern "system" {
    fn GetSecurityInfo(
        handle: Handle,
        object_type: i32,
        info: u32,
        owner: *mut Sid,
        group: *mut Sid,
        dacl: *mut *mut c_void,
        sacl: *mut *mut c_void,
        descriptor: *mut *mut c_void,
    ) -> u32;
    fn OpenProcessToken(process: Handle, access: u32, token: *mut Handle) -> i32;
    fn GetTokenInformation(
        token: Handle,
        class: i32,
        info: *mut c_void,
        size: u32,
        needed: *mut u32,
    ) -> i32;
    fn EqualSid(a: Sid, b: Sid) -> i32;
    fn IsWellKnownSid(sid: Sid, kind: i32) -> i32;
}

#[link(name = "kernel32")]
extern "system" {
    fn GetCurrentProcess() -> Handle;
    fn LocalFree(memory: *mut c_void) -> *mut c_void;
    fn GetFileInformationByHandleEx(file: Handle, class: i32, info: *mut c_void, size: u32) -> i32;
}

#[link(name = "winmm")]
extern "system" {
    fn timeBeginPeriod(period_ms: u32) -> u32;
    fn timeEndPeriod(period_ms: u32) -> u32;
}

#[link(name = "ws2_32")]
extern "system" {
    fn WSAPoll(sockets: *mut PollFd, count: u32, timeout_ms: i32) -> i32;
    fn recv(socket: usize, buffer: *mut u8, len: i32, flags: i32) -> i32;
}

/// Windows ends a wait at its next clock tick, 15.6 ms apart, unless the
/// program asks for a finer clock; it has one while this value lives.
struct FineClock(());

impl FineClock {
    /// For a wait of `timeout`; idle loops, which wait longer, do not need one.
    fn for_wait(timeout: Duration) -> Option<Self> {
        (timeout < Duration::from_millis(50)).then(|| {
            unsafe { timeBeginPeriod(1) };
            FineClock(())
        })
    }
}

impl Drop for FineClock {
    fn drop(&mut self) {
        unsafe { timeEndPeriod(1) };
    }
}

/// Opens the file itself, also when it is a socket or a link, to look at it.
fn open(path: &Path) -> io::Result<File> {
    const READ_CONTROL: u32 = 0x2_0000;
    const FILE_READ_ATTRIBUTES: u32 = 0x80;
    const BACKUP_SEMANTICS: u32 = 0x0200_0000;
    const OPEN_REPARSE_POINT: u32 = 0x0020_0000;
    OpenOptions::new()
        .access_mode(READ_CONTROL | FILE_READ_ATTRIBUTES)
        .custom_flags(BACKUP_SEMANTICS | OPEN_REPARSE_POINT)
        .open(path)
}

/// Whether the file at `path` is a Unix domain socket.
pub(crate) fn is_socket(path: &Path) -> bool {
    const FILE_ATTRIBUTE_TAG_INFO: i32 = 9;
    const REPARSE_POINT: u32 = 0x400;
    const UNIX_SOCKET_TAG: u32 = 0x8000_0023;
    let Ok(file) = open(path) else {
        return false;
    };
    let mut info = [0u32; 2]; // attributes, reparse tag
    let ok = unsafe {
        GetFileInformationByHandleEx(
            file.as_raw_handle(),
            FILE_ATTRIBUTE_TAG_INFO,
            info.as_mut_ptr().cast(),
            std::mem::size_of_val(&info) as u32,
        )
    };
    ok != 0 && info[0] & REPARSE_POINT != 0 && info[1] == UNIX_SOCKET_TAG
}

/// Refuses a socket that another account made: others may be able to put one
/// where clients look for it. The system and the administrators are trusted
/// (an elevated process makes files that belong to the administrators).
pub(crate) fn check_owner(path: &Path) -> io::Result<()> {
    const SE_FILE_OBJECT: i32 = 1;
    const OWNER: u32 = 1;
    const LOCAL_SYSTEM: i32 = 22;
    const ADMINISTRATORS: i32 = 26;
    let file = open(path)?;
    let mut owner: Sid = ptr::null_mut();
    let mut descriptor = ptr::null_mut();
    let error = unsafe {
        GetSecurityInfo(
            file.as_raw_handle(),
            SE_FILE_OBJECT,
            OWNER,
            &mut owner,
            ptr::null_mut(),
            ptr::null_mut(),
            ptr::null_mut(),
            &mut descriptor,
        )
    };
    if error != 0 {
        return Err(io::Error::from_raw_os_error(error as i32));
    }
    let trusted = unsafe {
        IsWellKnownSid(owner, LOCAL_SYSTEM) != 0
            || IsWellKnownSid(owner, ADMINISTRATORS) != 0
            || is_own_account(owner)
    };
    unsafe { LocalFree(descriptor) };
    if trusted {
        return Ok(());
    }
    Err(io::Error::new(
        io::ErrorKind::PermissionDenied,
        "the socket belongs to another account",
    ))
}

/// Whether this process runs as `sid`.
///
/// # Safety
/// `sid` points to a valid security identifier.
unsafe fn is_own_account(sid: Sid) -> bool {
    const TOKEN_QUERY: u32 = 8;
    const TOKEN_USER: i32 = 1;
    let mut token: Handle = ptr::null_mut();
    if OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) == 0 {
        return false;
    }
    let token = OwnedHandle::from_raw_handle(token);
    // A TOKEN_USER: the address of the account's identifier, which follows it.
    let mut user = [ptr::null_mut::<c_void>(); 32];
    let mut size = 0;
    GetTokenInformation(
        token.as_raw_handle(),
        TOKEN_USER,
        user.as_mut_ptr().cast(),
        std::mem::size_of_val(&user) as u32,
        &mut size,
    ) != 0
        && EqualSid(sid, user[0]) != 0
}

/// Waits up to `timeout` until `stream` has bytes to read or is closed; `false`
/// when neither happened. On Windows Server a read timeout ends 11 ms later.
pub(crate) fn wait_readable(stream: &impl AsRawSocket, timeout: Duration) -> io::Result<bool> {
    let mut fd = PollFd {
        socket: stream.as_raw_socket() as usize,
        events: POLLIN,
        revents: 0,
    };
    let ms = timeout.as_nanos().div_ceil(1_000_000).min(i32::MAX as u128) as i32;
    let _clock = FineClock::for_wait(timeout);
    match unsafe { WSAPoll(&mut fd, 1, ms) } {
        n if n < 0 => Err(io::Error::last_os_error()),
        n => Ok(n > 0),
    }
}

/// Whether the peer of `stream` still looks connected. Does not wait.
pub(crate) fn is_alive(stream: &impl AsRawSocket) -> bool {
    const MSG_PEEK: i32 = 2;
    let socket = stream.as_raw_socket() as usize;
    let mut fd = PollFd {
        socket,
        events: POLLIN,
        revents: 0,
    };
    match unsafe { WSAPoll(&mut fd, 1, 0) } {
        0 => true, // nothing to read, not closed
        1 if fd.revents & POLLIN != 0 => {
            let mut b = 0u8;
            unsafe { recv(socket, &mut b, 1, MSG_PEEK) > 0 }
        }
        _ => false, // closed (POLLHUP) or broken
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use uds_windows::{UnixListener, UnixStream};

    #[test]
    fn a_socket_is_known_by_its_kind_owner_and_peer() {
        let path = std::env::temp_dir().join(format!("spx-rust-{}.sock", std::process::id()));
        let _ = std::fs::remove_file(&path);
        let listener = UnixListener::bind(&path).unwrap();
        assert!(is_socket(&path));
        check_owner(&path).unwrap();

        let client = UnixStream::connect(&path).unwrap();
        let (mut server, _) = listener.accept().unwrap();
        assert!(is_alive(&client));
        assert!(!wait_readable(&client, Duration::from_millis(5)).unwrap());
        std::io::Write::write_all(&mut server, b"x").unwrap();
        assert!(wait_readable(&client, Duration::from_secs(5)).unwrap());
        assert!(is_alive(&client));
        drop(client);
        assert!(wait_readable(&server, Duration::from_secs(5)).unwrap());
        assert!(!is_alive(&server));
        std::fs::remove_file(&path).unwrap();
    }

    #[test]
    fn a_file_of_another_account_is_refused() {
        // Windows' own files belong to its installer.
        let system = Path::new(r"C:\Windows\System32\kernel32.dll");
        assert!(!is_socket(system));
        let error = check_owner(system).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
    }
}
