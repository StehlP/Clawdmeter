//! The Claude desktop app, for the `done` alert (Windows only): chats there
//! run no hooks, but the app shows a Windows notification when a reply is
//! ready. A thread polls which app each notification is from (never its text)
//! and whether a Claude window is in front. It does nothing while the alert is
//! off, and on other systems it never starts.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc};

/// What the watch saw.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ClaudeAppEvent {
    /// The Claude app showed a notification.
    Notified,
    /// A Claude window is in front (sent on every poll while it is).
    InFront,
}

/// The polling thread; it ends once this is dropped.
#[derive(Debug)]
pub struct ClaudeAppWatch {
    enabled: Arc<AtomicBool>,
    events: mpsc::Receiver<ClaudeAppEvent>,
}

impl ClaudeAppWatch {
    /// Start the thread, switched off.
    pub fn spawn() -> Self {
        let (tx, events) = mpsc::channel();
        let enabled = Arc::new(AtomicBool::new(false));
        start(Arc::clone(&enabled), tx);
        ClaudeAppWatch { enabled, events }
    }

    /// Follow the `done` alert's setting.
    pub fn set_enabled(&self, on: bool) {
        self.enabled.store(on, Ordering::Relaxed);
    }

    /// The events since the last call.
    pub fn poll(&self) -> Vec<ClaudeAppEvent> {
        self.events.try_iter().collect()
    }
}

/// Whether a notification's app is Claude, from its display name and its
/// AppUserModelID.
#[cfg_attr(not(windows), allow(dead_code))]
fn is_claude(name: &str, aumid: &str) -> bool {
    name.trim().eq_ignore_ascii_case("claude") || aumid.to_ascii_lowercase().contains("claude")
}

/// Whether a window of the Claude app is in front (Windows; never elsewhere).
pub fn in_front() -> bool {
    #[cfg(windows)]
    return win::claude_in_front();
    #[cfg(not(windows))]
    false
}

#[cfg(not(windows))]
fn start(_enabled: Arc<AtomicBool>, _tx: mpsc::Sender<ClaudeAppEvent>) {}

#[cfg(windows)]
fn start(enabled: Arc<AtomicBool>, tx: mpsc::Sender<ClaudeAppEvent>) {
    let spawned = std::thread::Builder::new().name("claude-app".into()).spawn(move || win::run(&enabled, &tx));
    if let Err(e) = spawned {
        log::warn!("Claude app notifications: {e}");
    }
}

#[cfg(windows)]
mod win {
    use std::collections::HashSet;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::{mpsc, Arc};
    use std::time::Duration;

    use windows::UI::Notifications::Management::{UserNotificationListener, UserNotificationListenerAccessStatus};
    use windows::UI::Notifications::{NotificationKinds, UserNotification};
    use windows_sys::Win32::Foundation::CloseHandle;
    use windows_sys::Win32::System::Threading::{
        OpenProcess, QueryFullProcessImageNameW, PROCESS_QUERY_LIMITED_INFORMATION,
    };
    use windows_sys::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId};

    use super::ClaudeAppEvent;

    const POLL: Duration = Duration::from_secs(2);
    /// Lets the hook's own alert for the same turn land first.
    const SETTLE: Duration = Duration::from_millis(1500);

    pub fn run(enabled: &Arc<AtomicBool>, tx: &mpsc::Sender<ClaudeAppEvent>) {
        // The notifications already seen; `None` until the first reading.
        let mut seen: Option<HashSet<u32>> = None;
        let mut listener: Option<UserNotificationListener> = None;
        let mut last_error = String::new();
        loop {
            std::thread::sleep(POLL);
            // The watch was dropped.
            if Arc::strong_count(enabled) == 1 {
                return;
            }
            if !enabled.load(Ordering::Relaxed) {
                seen = None;
                continue;
            }
            if claude_in_front() && tx.send(ClaudeAppEvent::InFront).is_err() {
                return;
            }
            let read = match &listener {
                Some(l) => claude_notifications(l),
                None => open().and_then(|l| claude_notifications(listener.insert(l))),
            };
            match read {
                Ok(ids) => {
                    if seen.is_none() {
                        log::info!("following the Claude app's notifications");
                    }
                    last_error.clear();
                    let new = seen.as_ref().is_some_and(|s| ids.iter().any(|id| !s.contains(id)));
                    seen = Some(ids);
                    if new {
                        std::thread::sleep(SETTLE);
                        log::info!("the Claude app showed a notification");
                        if tx.send(ClaudeAppEvent::Notified).is_err() {
                            return;
                        }
                    }
                }
                Err(e) => {
                    listener = None;
                    // Once per problem, not every two seconds.
                    if e != last_error {
                        log::warn!("Claude app notifications: {e}");
                        last_error = e;
                    }
                }
            }
        }
    }

    fn open() -> Result<UserNotificationListener, String> {
        let listener = UserNotificationListener::Current().map_err(|e| e.to_string())?;
        let access = listener.RequestAccessAsync().and_then(|op| op.join()).map_err(|e| e.to_string())?;
        if access == UserNotificationListenerAccessStatus::Allowed {
            Ok(listener)
        } else {
            Err("Windows doesn't let apps read notifications (Settings, Privacy & security, Notifications)".into())
        }
    }

    fn claude_notifications(listener: &UserNotificationListener) -> Result<HashSet<u32>, String> {
        let read = || -> windows::core::Result<HashSet<u32>> {
            let list = listener.GetNotificationsAsync(NotificationKinds::Toast)?.join()?;
            let mut ids = HashSet::new();
            for i in 0..list.Size()? {
                // One that was dismissed meanwhile is skipped.
                let Ok(n) = list.GetAt(i) else { continue };
                if from_claude(&n) {
                    ids.insert(n.Id()?);
                }
            }
            Ok(ids)
        };
        read().map_err(|e| e.to_string())
    }

    fn from_claude(n: &UserNotification) -> bool {
        let Ok(app) = n.AppInfo() else { return false };
        let name = app.DisplayInfo().and_then(|d| d.DisplayName()).map(|s| s.to_string()).unwrap_or_default();
        let aumid = app.AppUserModelId().map(|s| s.to_string()).unwrap_or_default();
        super::is_claude(&name, &aumid)
    }

    /// Whether the window in front belongs to `claude.exe`.
    pub fn claude_in_front() -> bool {
        let mut buf = [0u16; 1024];
        let mut len = buf.len() as u32;
        // SAFETY: plain queries; the handle is closed, and `len` is the
        // buffer's length going in and the characters written coming out.
        let ok = unsafe {
            let mut pid = 0u32;
            GetWindowThreadProcessId(GetForegroundWindow(), &mut pid);
            if pid == 0 {
                return false;
            }
            let process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
            if process.is_null() {
                return false;
            }
            let ok = QueryFullProcessImageNameW(process, 0, buf.as_mut_ptr(), &mut len);
            CloseHandle(process);
            ok
        };
        let path = String::from_utf16_lossy(&buf[..len as usize]);
        ok != 0 && path.rsplit('\\').next().is_some_and(|f| f.eq_ignore_ascii_case("claude.exe"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tells_claude_from_other_apps() {
        assert!(is_claude("Claude", ""));
        assert!(is_claude("", "Claude_pzs8sxrjxfjjc!Claude"));
        assert!(is_claude("", "com.squirrel.AnthropicClaude.claude"));
        assert!(!is_claude("Google Chrome", "Chrome"));
        assert!(!is_claude("", ""));
    }

    #[test]
    fn a_watch_starts_quiet() {
        let w = ClaudeAppWatch::spawn();
        w.set_enabled(false);
        assert!(w.poll().is_empty());
    }
}
