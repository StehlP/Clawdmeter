//! The Claude Code sessions for the device's sessions page
//! (`clawdmeter_core::sessions`): the hook's side, which keeps one file per
//! session; the daemon's, which sends them to the board; and opening the one
//! whose planet was tapped.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use clawdmeter_ble::DeviceLink;
use clawdmeter_core::attention::AlertKind;
use clawdmeter_core::sessions::{Record, Tracker};
use serde_json::Value;

/// The same frame is sent again this often, for a board that restarted (s).
const REPEAT_EVERY: i64 = 30;
/// Files of sessions long gone are deleted after this long.
const KEEP_FILES: Duration = Duration::from_secs(24 * 60 * 60);
/// How often a session's process is looked for (s).
const ALIVE_EVERY: i64 = 10;

fn dir(state_dir: &Path) -> PathBuf {
    state_dir.join("sessions")
}

/// What the hook knows of where its session runs.
#[derive(Debug, Clone, Default)]
pub struct Origin {
    /// `CLAUDE_PROJECT_DIR`: the folder the session was started in, whatever
    /// Claude has changed to since.
    pub project: Option<String>,
    /// `CLAUDE_CODE_HOST_SESSION_ID`: the Claude app's id for it.
    pub host: Option<String>,
}

impl Origin {
    /// From the hook's own environment.
    pub fn from_env() -> Self {
        let var = |k| std::env::var(k).ok().filter(|v| !v.is_empty());
        Origin { project: var("CLAUDE_PROJECT_DIR"), host: var("CLAUDE_CODE_HOST_SESSION_ID") }
    }
}

/// The hook: note this event in the session's file.
pub fn note(v: &Value, origin: &Origin, state_dir: &Path, now: u64) -> io::Result<()> {
    let text = |k: &str| v.get(k).and_then(Value::as_str);
    let (Some(session), Some(event)) = (text("session_id"), text("hook_event_name")) else { return Ok(()) };
    let plain = |b: u8| b.is_ascii_alphanumeric() || b == b'-' || b == b'_';
    if session.is_empty() || session.len() > 80 || !session.bytes().all(plain) {
        return Ok(());
    }
    let kind = match event {
        "Notification" | "PreToolUse" => match AlertKind::from_hook(Some(event), text("notification_type")) {
            Some(k) => Some(k.as_str().to_owned()),
            // It only reports something: the session is as it was.
            None => return Ok(()),
        },
        _ => None,
    };
    let dir = dir(state_dir);
    fs::create_dir_all(&dir)?;
    let file = dir.join(format!("{session}.json"));
    let before = read(&file).unwrap_or_default();
    let folder = origin.project.clone().or(Some(before.d).filter(|d| !d.is_empty()));
    let record = Record {
        t: now as i64,
        e: event.to_owned(),
        k: kind,
        d: folder.or_else(|| text("cwd").map(str::to_owned)).unwrap_or_default(),
        p: if origin.host.is_some() { None } else { before.p.or_else(window::claude_process) },
        h: origin.host.clone(),
    };
    let tmp = dir.join(format!("{session}.{}", std::process::id()));
    fs::write(&tmp, serde_json::to_string(&record)?)?;
    fs::rename(&tmp, &file).inspect_err(|_| {
        let _ = fs::remove_file(&tmp);
    })
}

fn read(file: &Path) -> Option<Record> {
    serde_json::from_str(&fs::read_to_string(file).ok()?).ok()
}

/// Every session file, the old ones deleted on the way.
fn read_all(dir: &Path, now: SystemTime) -> Vec<(String, Record)> {
    let Ok(entries) = fs::read_dir(dir) else { return Vec::new() };
    let mut out = Vec::new();
    for file in entries.flatten() {
        let path = file.path();
        let age = file.metadata().and_then(|m| m.modified()).ok().and_then(|t| now.duration_since(t).ok());
        if age.is_some_and(|a| a > KEEP_FILES) {
            let _ = fs::remove_file(&path);
            continue;
        }
        let name = path.file_name().and_then(|n| n.to_str()).and_then(|n| n.strip_suffix(".json"));
        if let (Some(session), Some(record)) = (name, read(&path)) {
            out.push((session.to_owned(), record));
        }
    }
    out
}

/// The daemon's side.
#[derive(Debug, Default)]
pub struct Sessions {
    state_dir: PathBuf,
    tracker: Tracker,
    /// The last frame this board took, and when.
    sent: Option<(Vec<u8>, i64)>,
    /// Processes seen to have ended.
    ended: Vec<u32>,
    alive_at: i64,
}

impl Sessions {
    /// Follow the files under this state dir.
    pub fn new(state_dir: &Path) -> Self {
        Sessions { state_dir: state_dir.to_path_buf(), ..Sessions::default() }
    }

    fn records(&mut self, now: i64) -> Vec<(String, Record)> {
        let mut all = read_all(&dir(&self.state_dir), SystemTime::now());
        // The app's own look at `/usage` is no session of yours.
        all.retain(|(_, r)| Path::new(&r.d) != self.state_dir);
        // In a terminal, Claude Code's process ends with its session.
        if now - self.alive_at >= ALIVE_EVERY {
            self.alive_at = now;
            let pids: Vec<u32> = all.iter().filter_map(|(_, r)| r.p).collect();
            self.ended = window::ended(&pids);
        }
        all.retain(|(_, r)| r.p.is_none_or(|p| !self.ended.contains(&p)));
        all
    }

    /// One daemon tick. `link` is `None` while there is no board that has the
    /// page and can take a frame.
    pub async fn tick(&mut self, link: Option<&DeviceLink>, names: bool, now: i64) {
        let Some(link) = link else {
            self.sent = None;
            return;
        };
        let records = self.records(now);
        let frame = self.tracker.frame(&records, names, now);
        if self.sent.as_ref().is_some_and(|(f, at)| *f == frame && now - at < REPEAT_EVERY) {
            return;
        }
        match link.write_frame(&frame).await {
            Ok(()) => self.sent = Some((frame, now)),
            Err(e) => log::debug!("sessions not sent: {e}"),
        }
    }

    /// The board's planet `id` was tapped: bring its session to the front.
    pub fn open(&self, id: u8) {
        let Some(session) = self.tracker.session(id) else { return };
        let Some(record) = read(&dir(&self.state_dir).join(format!("{session}.json"))) else { return };
        let how = match (record.link(), record.p) {
            (Some(link), _) => window::open_link(&link),
            (None, Some(p)) => window::raise(p),
            (None, None) => Err("it isn't known where it runs".into()),
        };
        match how {
            Ok(()) => log::info!("opened a session for the device"),
            Err(e) => log::warn!("couldn't open the session asked for by the device: {e}"),
        }
    }
}

/// Processes and windows.
#[cfg(windows)]
mod window {
    use std::collections::HashMap;

    use windows_sys::Win32::Foundation::{CloseHandle, HWND, INVALID_HANDLE_VALUE, LPARAM};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
    };
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{SendInput, INPUT, INPUT_MOUSE};
    use windows_sys::Win32::UI::Shell::ShellExecuteW;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        AllowSetForegroundWindow, EnumWindows, GetWindow, GetWindowTextLengthW, GetWindowThreadProcessId, IsIconic,
        IsWindowVisible, SetForegroundWindow, ShowWindow, ASFW_ANY, GW_OWNER, SW_RESTORE, SW_SHOWNORMAL,
    };

    /// Each process's parent and file name.
    fn processes() -> HashMap<u32, (u32, String)> {
        let mut all = HashMap::new();
        // SAFETY: the snapshot is checked, read with an entry of the size it
        // states, and closed.
        unsafe {
            let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if snap == INVALID_HANDLE_VALUE {
                return all;
            }
            let mut e: PROCESSENTRY32W = std::mem::zeroed();
            e.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
            let mut more = Process32FirstW(snap, &mut e);
            while more != 0 {
                let len = e.szExeFile.iter().position(|c| *c == 0).unwrap_or(e.szExeFile.len());
                let name = String::from_utf16_lossy(&e.szExeFile[..len]).to_ascii_lowercase();
                all.insert(e.th32ProcessID, (e.th32ParentProcessID, name));
                more = Process32NextW(snap, &mut e);
            }
            CloseHandle(snap);
        }
        all
    }

    fn is_claude(name: &str) -> bool {
        name.starts_with("claude") || name == "node.exe" || name == "bun.exe"
    }

    /// `pid`, its parent, and so on up.
    fn line(all: &HashMap<u32, (u32, String)>, pid: u32) -> Vec<u32> {
        let mut up = vec![pid];
        while let Some((parent, _)) = all.get(up.last().expect("never empty")) {
            if up.contains(parent) || !all.contains_key(parent) || up.len() > 16 {
                break;
            }
            up.push(*parent);
        }
        up
    }

    /// The Claude Code process this hook was started by.
    pub fn claude_process() -> Option<u32> {
        let all = processes();
        line(&all, std::process::id()).into_iter().skip(1).find(|p| is_claude(&all[p].1))
    }

    /// Those of `pids` that are no Claude Code any more.
    pub fn ended(pids: &[u32]) -> Vec<u32> {
        if pids.is_empty() {
            return Vec::new();
        }
        let all = processes();
        if all.is_empty() {
            return Vec::new();
        }
        pids.iter().copied().filter(|p| !all.get(p).is_some_and(|(_, n)| is_claude(n))).collect()
    }

    /// Windows lets a program raise a window only after some input of its
    /// own: an empty mouse event, which moves nothing.
    fn may_raise() {
        // SAFETY: an all-zero INPUT of the mouse kind is a valid empty event.
        unsafe {
            let mut i: INPUT = std::mem::zeroed();
            i.r#type = INPUT_MOUSE;
            SendInput(1, &i, std::mem::size_of::<INPUT>() as i32);
            AllowSetForegroundWindow(ASFW_ANY);
        }
    }

    /// Hand a `claude://` link to the Claude app, which comes to the front.
    pub fn open_link(link: &str) -> Result<(), String> {
        let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
        let (verb, link) = (wide("open"), wide(link));
        may_raise();
        // SAFETY: both strings end in a zero and outlive the call.
        let r = unsafe {
            ShellExecuteW(
                std::ptr::null_mut(),
                verb.as_ptr(),
                link.as_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                SW_SHOWNORMAL,
            )
        };
        // Above 32 is success.
        (r as usize > 32).then_some(()).ok_or_else(|| format!("the Claude app didn't take it ({})", r as usize))
    }

    struct Search {
        pid: u32,
        found: HWND,
    }

    unsafe extern "system" fn is_main_window(h: HWND, arg: LPARAM) -> i32 {
        // SAFETY: `arg` is the `Search` that `main_window` keeps alive.
        unsafe {
            let s = &mut *(arg as *mut Search);
            let mut pid = 0;
            GetWindowThreadProcessId(h, &mut pid);
            let main = pid == s.pid
                && IsWindowVisible(h) != 0
                && GetWindow(h, GW_OWNER).is_null()
                && GetWindowTextLengthW(h) > 0;
            if main {
                s.found = h;
            }
            i32::from(!main)
        }
    }

    fn main_window(pid: u32) -> Option<HWND> {
        let mut s = Search { pid, found: std::ptr::null_mut() };
        // SAFETY: `s` outlives the enumeration.
        unsafe { EnumWindows(Some(is_main_window), &mut s as *mut Search as LPARAM) };
        (!s.found.is_null()).then_some(s.found)
    }

    /// Bring the window a Claude Code process runs in to the front: its
    /// terminal's or its editor's, whichever comes first above it.
    pub fn raise(pid: u32) -> Result<(), String> {
        let all = processes();
        if !all.get(&pid).is_some_and(|(_, n)| is_claude(n)) {
            return Err("it has ended".into());
        }
        // Explorer started them all; its window is none of theirs.
        let up = line(&all, pid).into_iter().take_while(|p| all[p].1 != "explorer.exe");
        let h = up.into_iter().find_map(main_window).ok_or("no window found")?;
        may_raise();
        // SAFETY: a window handle just listed; a stale one only fails.
        let ok = unsafe {
            if IsIconic(h) != 0 {
                ShowWindow(h, SW_RESTORE);
            }
            SetForegroundWindow(h) != 0
        };
        ok.then_some(()).ok_or_else(|| "Windows kept it in the background".into())
    }
}

/// Elsewhere only the Claude app's sessions open.
#[cfg(not(windows))]
mod window {
    use std::process::{Command, Stdio};

    pub fn claude_process() -> Option<u32> {
        None
    }

    pub fn ended(_pids: &[u32]) -> Vec<u32> {
        Vec::new()
    }

    pub fn open_link(link: &str) -> Result<(), String> {
        let program = if cfg!(target_os = "macos") { "open" } else { "xdg-open" };
        let mut child = Command::new(program)
            .arg(link)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|e| e.to_string())?;
        std::thread::spawn(move || child.wait());
        Ok(())
    }

    pub fn raise(_pid: u32) -> Result<(), String> {
        Err("only the Claude app's sessions open on this system".into())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn state(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("cm-sessions-{tag}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        d
    }

    #[test]
    fn the_hook_keeps_one_file_per_session() {
        let d = state("note");
        let app = Origin { project: Some("/w/site".into()), host: Some("local_1-a".into()) };
        let ev = |e: &str| json!({"session_id": "s-1", "hook_event_name": e, "cwd": "/w/site/src", "prompt": "secret"});
        note(&ev("UserPromptSubmit"), &app, &d, 100).unwrap();
        let file = d.join("sessions/s-1.json");
        let r = read(&file).unwrap();
        assert_eq!((r.t, r.e.as_str(), r.d.as_str(), r.p), (100, "UserPromptSubmit", "/w/site", None));
        assert_eq!(r.h.as_deref(), Some("local_1-a"));
        assert!(!fs::read_to_string(&file).unwrap().contains("secret"));
        // A notification that asks for nothing changes nothing.
        let mut told = ev("Notification");
        told["notification_type"] = json!("auth_success");
        note(&told, &app, &d, 110).unwrap();
        assert_eq!(read(&file).unwrap().t, 100);
        told["notification_type"] = json!("permission_prompt");
        note(&told, &app, &d, 120).unwrap();
        assert_eq!(read(&file).unwrap().k.as_deref(), Some("permission"));
        // Without the folder Claude Code names, the first one seen is kept.
        let mut other = json!({"session_id": "s-2", "hook_event_name": "Stop", "cwd": "/w/api"});
        note(&other, &Origin::default(), &d, 1).unwrap();
        other["cwd"] = json!("/w/api/deep");
        note(&other, &Origin::default(), &d, 2).unwrap();
        assert_eq!(read(&d.join("sessions/s-2.json")).unwrap().d, "/w/api");
        // An id that isn't one never names a file.
        for bad in ["", "../x", "a/b", "a.b"] {
            note(&json!({"session_id": bad, "hook_event_name": "Stop"}), &app, &d, 1).unwrap();
        }
        assert_eq!(fs::read_dir(d.join("sessions")).unwrap().count(), 2);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn the_daemon_reads_them_and_drops_the_old() {
        let d = state("read");
        let own = Origin { project: Some(d.display().to_string()), host: None };
        let app = Origin { project: Some("/w/site".into()), host: Some("local_1".into()) };
        let stop = |s: &str| json!({"session_id": s, "hook_event_name": "Stop"});
        note(&stop("mine"), &app, &d, 100).unwrap();
        note(&stop("probe"), &own, &d, 100).unwrap();
        note(&stop("old"), &app, &d, 100).unwrap();
        let long_ago = SystemTime::now() - 2 * KEEP_FILES;
        let old = fs::OpenOptions::new().write(true).open(d.join("sessions/old.json")).unwrap();
        old.set_modified(long_ago).unwrap();
        drop(old);
        let mut s = Sessions::new(&d);
        let got = s.records(100);
        assert_eq!(got.iter().map(|(s, _)| s.as_str()).collect::<Vec<_>>(), ["mine"]);
        assert!(!d.join("sessions/old.json").exists());
        let _ = fs::remove_dir_all(&d);
    }
}
