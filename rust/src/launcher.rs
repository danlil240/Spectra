//! Find a running Spectra broker, or start `spectra-backend`.
//!
//! Mirrors `python/spectra/_launcher.py` and the C++ publisher discovery in
//! `src/ipc/publisher_client.cpp`, so Rust, Python and C++ clients all meet
//! on the same broker socket.

use std::collections::HashSet;
use std::env;
use std::fs;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::thread;
use std::time::{Duration, Instant, SystemTime};

use crate::error::{Error, Result};
use crate::transport::open_stream;

const EXE: &str = if cfg!(windows) { ".exe" } else { "" };

/// Directory the C++ side puts broker sockets in (`ipc::runtime_dir()`).
pub(crate) fn runtime_socket_dir() -> PathBuf {
    if cfg!(windows) {
        return env::temp_dir().join("spectra");
    }
    if let Some(xdg) = env::var_os("XDG_RUNTIME_DIR") {
        let xdg = PathBuf::from(xdg);
        if !xdg.as_os_str().is_empty() && socket_path_fits(&xdg.join("spectra-4194304.sock")) {
            return xdg;
        }
    }
    posix_temp_dir()
}

fn posix_temp_dir() -> PathBuf {
    for var in ["TMPDIR", "TMP", "TEMP", "TEMPDIR"] {
        if let Some(v) = env::var_os(var) {
            let p = PathBuf::from(v);
            if p.is_dir() {
                return p;
            }
            break;
        }
    }
    PathBuf::from("/tmp")
}

fn sun_path_max() -> usize {
    if cfg!(any(target_os = "linux", windows)) {
        108
    } else {
        104
    }
}

fn socket_path_fits(path: &Path) -> bool {
    path.as_os_str().len() < sun_path_max()
}

/// Connect, then check the server did not accept-and-close (a dying backend).
pub(crate) fn can_connect(path: &str) -> bool {
    let Ok(mut s) = open_stream(path) else {
        return false;
    };
    let _ = s.set_read_timeout(Some(Duration::from_millis(50)));
    let mut b = [0u8; 1];
    !matches!(s.read(&mut b), Ok(0))
}

/// Whether others can put files into `dir`, such as /tmp: one there may pose as a backend.
#[cfg(unix)]
fn is_shared(dir: &Path) -> bool {
    use std::os::unix::fs::MetadataExt;
    fs::metadata(dir).map_or(true, |m| m.mode() & 0o022 != 0)
}

#[cfg(unix)]
fn is_own(path: &Path) -> bool {
    use std::os::unix::fs::MetadataExt;
    // SAFETY: geteuid() has no preconditions and cannot fail.
    fs::symlink_metadata(path).is_ok_and(|m| m.uid() == unsafe { libc::geteuid() })
}

// On Windows `transport::open_stream()` asks whose the socket is.
#[cfg(not(unix))]
fn is_shared(_: &Path) -> bool {
    false
}

#[cfg(not(unix))]
fn is_own(_: &Path) -> bool {
    true
}

/// The broker sockets in `dir`, live or not, newest first.
fn broker_sockets(dir: &Path) -> Vec<String> {
    let Ok(entries) = fs::read_dir(dir) else {
        return Vec::new();
    };
    let shared = is_shared(dir);
    let mut out = Vec::new();
    for e in entries.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if !name.starts_with("spectra-") || !name.ends_with(".sock") {
            continue;
        }
        if name.starts_with("spectra-auto-") {
            continue; // UI automation socket, not the broker
        }
        if shared && !is_own(&e.path()) {
            continue;
        }
        let mtime = e
            .metadata()
            .and_then(|m| m.modified())
            .unwrap_or(SystemTime::UNIX_EPOCH);
        out.push((mtime, e.path().to_string_lossy().into_owned()));
    }
    out.sort_by_key(|s: &(SystemTime, String)| std::cmp::Reverse(s.0));
    out.into_iter().map(|(_, p)| p).collect()
}

/// Live broker sockets in `dir` that are not in `exclude`, newest first. Each is
/// probed when it is asked for: the probe of a live one takes a moment.
fn live_brokers<'a>(dir: &Path, exclude: &'a HashSet<String>) -> impl Iterator<Item = String> + 'a {
    broker_sockets(dir)
        .into_iter()
        .filter(|p| !exclude.contains(p) && can_connect(p))
}

/// Candidate socket paths in order of preference. They are not probed: the
/// handshake that the publisher does with a candidate tells whether it lives.
pub(crate) fn socket_candidates(explicit: Option<&str>) -> Vec<String> {
    match pinned_socket(explicit) {
        Some(p) => vec![p],
        None => broker_sockets(&runtime_socket_dir()),
    }
}

/// The socket the caller or `SPECTRA_SOCKET` names.
fn pinned_socket(explicit: Option<&str>) -> Option<String> {
    explicit
        .map(str::to_string)
        .filter(|p| !p.is_empty())
        .or_else(|| env::var("SPECTRA_SOCKET").ok().filter(|p| !p.is_empty()))
}

/// Preferred socket path, or "" when no broker is running yet.
pub(crate) fn resolve_socket_path(explicit: Option<&str>) -> String {
    pinned_socket(explicit)
        .or_else(|| live_brokers(&runtime_socket_dir(), &HashSet::new()).next())
        .unwrap_or_default()
}

fn is_executable(p: &Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let Ok(meta) = fs::metadata(p) else {
            return false;
        };
        meta.is_file() && meta.permissions().mode() & 0o111 != 0
    }
    #[cfg(not(unix))]
    {
        p.is_file()
    }
}

/// ELF, Mach-O or PE executable (not a script wrapper such as a pip shim).
fn is_native_binary(p: &Path) -> bool {
    let Ok(mut f) = fs::File::open(p) else {
        return false;
    };
    let mut m = [0u8; 4];
    if f.read_exact(&mut m).is_err() {
        return false;
    }
    m == *b"\x7fELF"
        || [
            [0xfe, 0xed, 0xfa, 0xce],
            [0xfe, 0xed, 0xfa, 0xcf],
            [0xcf, 0xfa, 0xed, 0xfe],
            [0xce, 0xfa, 0xed, 0xfe],
        ]
        .contains(&m)
        || m[..2] == *b"MZ"
}

/// Locate the `spectra-backend` executable.
///
/// Order: `$SPECTRA_BACKEND_PATH`, `$SPECTRA_BACKEND`, next to the running
/// executable, a `build/` directory of the Spectra checkout this crate was
/// built from, then `PATH`.
pub(crate) fn find_backend_binary() -> Option<PathBuf> {
    for var in ["SPECTRA_BACKEND_PATH", "SPECTRA_BACKEND"] {
        if let Some(v) = env::var_os(var) {
            let p = PathBuf::from(v);
            if is_executable(&p) {
                return Some(p);
            }
        }
    }
    let name = format!("spectra-backend{EXE}");
    if let Ok(exe) = env::current_exe() {
        if let Some(dir) = exe.parent() {
            let p = dir.join(&name);
            if is_executable(&p) {
                return Some(p);
            }
        }
    }
    // Developer checkout: <repo>/rust is this crate, <repo>/build the C++ build.
    let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    for dir in [
        "build",
        "build_release",
        "build-release",
        "build_debug",
        "build-debug",
        "out/build",
    ] {
        let p = repo.join(dir).join(&name);
        if is_executable(&p) {
            return Some(p);
        }
    }
    if let Some(path) = env::var_os("PATH") {
        for dir in env::split_paths(&path) {
            let p = dir.join(&name);
            if is_executable(&p) && is_native_binary(&p) {
                return Some(p);
            }
        }
    }
    None
}

fn install_hint() -> &'static str {
    "Install Spectra (a release package, Homebrew, or `pip install spectra-plot`, which \
     bundles the backend), put spectra-backend on PATH, or set SPECTRA_BACKEND_PATH to the \
     executable."
}

fn read_tail(path: &Path, max: u64) -> String {
    let Ok(mut f) = fs::File::open(path) else {
        return String::new();
    };
    let len = f.metadata().map(|m| m.len()).unwrap_or(0);
    let _ = f.seek(SeekFrom::Start(len.saturating_sub(max)));
    let mut s = String::new();
    let mut buf = Vec::new();
    if f.read_to_end(&mut buf).is_ok() {
        s = String::from_utf8_lossy(&buf).trim_end().to_string();
    }
    s
}

pub(crate) fn current_brokers() -> HashSet<String> {
    broker_sockets(&runtime_socket_dir()).into_iter().collect()
}

/// Make sure a backend is listening. Returns the socket path in use.
pub(crate) fn ensure_backend(socket_path: &str, timeout: Duration) -> Result<String> {
    ensure_backend_excluding(socket_path, timeout, &HashSet::new())
}

/// [`ensure_backend`], never reusing a socket in `exclude` (for example an
/// in-process app's topic broker, which cannot host figures).
pub(crate) fn ensure_backend_excluding(
    socket_path: &str,
    timeout: Duration,
    exclude: &HashSet<String>,
) -> Result<String> {
    let socket_path = if exclude.contains(socket_path) {
        ""
    } else {
        socket_path
    };
    if !socket_path.is_empty() && can_connect(socket_path) {
        return Ok(socket_path.to_string());
    }
    if let Some(found) = live_brokers(&runtime_socket_dir(), exclude).next() {
        if socket_path.is_empty() || found == socket_path {
            return Ok(found);
        }
    }

    let binary = find_backend_binary().ok_or_else(|| {
        Error::BackendNotFound(format!(
            "spectra-backend{EXE} was not found. {}",
            install_hint()
        ))
    })?;

    let mut socket_path = socket_path.to_string();
    if !socket_path.is_empty() && !socket_path_fits(Path::new(&socket_path)) {
        return Err(Error::invalid(format!(
            "socket path is too long for a Unix domain socket ({} bytes, limit {}): {socket_path}",
            socket_path.len(),
            sun_path_max() - 1
        )));
    }
    if socket_path.is_empty() && !cfg!(windows) {
        if let Some(xdg) = env::var_os("XDG_RUNTIME_DIR") {
            if runtime_socket_dir().as_path() != std::path::Path::new(&xdg) {
                // XDG_RUNTIME_DIR too long for sun_path: pin a short path instead.
                socket_path = runtime_socket_dir()
                    .join(format!("spectra-{}.sock", std::process::id()))
                    .to_string_lossy()
                    .into_owned();
            }
        }
    }
    if !socket_path.is_empty() {
        if let Some(dir) = Path::new(&socket_path).parent() {
            let _ = fs::create_dir_all(dir);
        }
        // Refuse to unlink a regular file, symlink, or directory at SPECTRA_SOCKET.
        if let Ok(meta) = fs::symlink_metadata(&socket_path) {
            #[cfg(unix)]
            let is_socket = std::os::unix::fs::FileTypeExt::is_socket(&meta.file_type());
            #[cfg(windows)]
            let is_socket = !meta.is_dir() && crate::windows::is_socket(socket_path.as_ref());
            if !is_socket {
                return Err(Error::invalid(format!(
                    "refusing to overwrite non-socket path '{socket_path}'; check SPECTRA_SOCKET"
                )));
            }
            let _ = fs::remove_file(&socket_path);
        }
    }

    let (log_path, owns_log) = match env::var_os("SPECTRA_DEBUG_LOG") {
        Some(p) => (PathBuf::from(p), false),
        None => (
            env::temp_dir().join(format!(
                "spectra-backend-{}-{}.log",
                std::process::id(),
                SystemTime::now()
                    .duration_since(SystemTime::UNIX_EPOCH)
                    .map(|d| d.as_nanos())
                    .unwrap_or(0)
            )),
            true,
        ),
    };
    let log_file = fs::File::create(&log_path)?;

    let before = if socket_path.is_empty() {
        current_brokers()
    } else {
        HashSet::new()
    };

    let mut cmd = Command::new(&binary);
    // The daemon we start ends itself once the last window is closed and no
    // client is connected. One started by hand stays up as a broker.
    cmd.arg("--idle-exit");
    if !socket_path.is_empty() {
        cmd.arg("--socket").arg(&socket_path);
    }
    cmd.stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::from(log_file));
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        cmd.process_group(0); // outlive Ctrl-C of the client, like start_new_session
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x0800_0000 | 0x0000_0200); // CREATE_NO_WINDOW | NEW_PROCESS_GROUP
    }
    let mut child = cmd
        .spawn()
        .map_err(|e| Error::BackendNotFound(format!("cannot start {}: {e}", binary.display())))?;

    let started = |path: String| -> Result<String> {
        if owns_log {
            let _ = fs::remove_file(&log_path);
        }
        Ok(path)
    };

    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        if !socket_path.is_empty() {
            if can_connect(&socket_path) {
                return started(socket_path);
            }
        } else {
            let mut fresh: Vec<_> = current_brokers().difference(&before).cloned().collect();
            fresh.sort();
            if let Some(p) = fresh.into_iter().find(|p| can_connect(p)) {
                return started(p);
            }
        }
        if let Ok(Some(_)) = child.try_wait() {
            break;
        }
        thread::sleep(Duration::from_millis(50));
    }

    let status = child.try_wait().ok().flatten();
    let tail = read_tail(&log_path, 8192);
    if owns_log {
        let _ = fs::remove_file(&log_path);
    }
    let what = match status {
        Some(s) => format!("spectra-backend exited during startup ({s})"),
        None => format!("spectra-backend did not start within {timeout:?}"),
    };
    let mut msg = format!("{what}. Binary: {}", binary.display());
    if !tail.is_empty() {
        msg.push_str("\nBackend stderr:\n");
        msg.push_str(&tail);
    }
    Err(Error::BackendNotFound(msg))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn explicit_socket_wins() {
        assert_eq!(
            socket_candidates(Some("/tmp/x.sock")),
            vec!["/tmp/x.sock".to_string()]
        );
    }

    #[test]
    fn runtime_dir_is_absolute() {
        assert!(runtime_socket_dir().is_absolute());
    }

    #[cfg(unix)]
    #[test]
    fn brokers_are_probed_one_by_one() {
        use std::os::unix::net::UnixListener;
        let dir = env::temp_dir().join(format!("spectra-rust-probe-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let listeners: Vec<_> = (1..=2)
            .map(|n| UnixListener::bind(dir.join(format!("spectra-{n}.sock"))).unwrap())
            .collect();
        let none = HashSet::new();
        let first = live_brokers(&dir, &none).next().unwrap();
        let probed = listeners
            .iter()
            .filter(|l| {
                l.set_nonblocking(true).unwrap();
                l.accept().is_ok()
            })
            .count();
        assert_eq!(probed, 1);
        let rest: Vec<_> = live_brokers(&dir, &HashSet::from([first.clone()])).collect();
        assert_eq!(rest.len(), 1);
        assert_ne!(rest[0], first);
        let _ = fs::remove_dir_all(&dir);
    }

    /// Only as root can a test make a file of another account.
    #[cfg(unix)]
    #[test]
    fn a_socket_of_another_account_is_ignored_in_a_shared_directory() {
        use std::os::unix::fs::{lchown, PermissionsExt};
        use std::os::unix::net::UnixListener;
        let dir = env::temp_dir().join(format!("spectra-rust-owner-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let path = dir.join("spectra-1.sock");
        let _listener = UnixListener::bind(&path).unwrap();
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o1777)).unwrap();
        assert_eq!(broker_sockets(&dir).len(), 1);
        if lchown(&path, Some(1), None).is_ok() {
            assert!(broker_sockets(&dir).is_empty());
            // Nobody else can write to this one: whoever set it up is trusted.
            fs::set_permissions(&dir, fs::Permissions::from_mode(0o700)).unwrap();
            assert_eq!(broker_sockets(&dir).len(), 1);
        }
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn dead_socket_is_not_connectable() {
        assert!(!can_connect("/nonexistent/spectra-1.sock"));
    }

    #[test]
    fn refuses_to_overwrite_regular_file_at_socket_path() {
        let path = env::temp_dir().join(format!("spectra-rust-dx10-{}.txt", std::process::id()));
        fs::write(&path, b"keep me").expect("write temp file");
        let res = ensure_backend(path.to_str().unwrap(), Duration::from_millis(100));
        // Even if spectra-backend is absent, if found it must fail with Invalid and never delete the file.
        assert!(res.is_err());
        assert_eq!(
            fs::read(&path).expect("file must remain intact"),
            b"keep me"
        );
        let _ = fs::remove_file(&path);
    }
}
