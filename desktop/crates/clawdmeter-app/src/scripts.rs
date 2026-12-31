//! The files a board button runs (the "Run a script" action). The board sends
//! only which press it was (`{"run":n}`); the file is the one chosen for that
//! press on the Device page, kept in this computer's config, and it runs with
//! the user's own rights. One run per press at a time.

use std::fs::File;
use std::io;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};

use clawdmeter_core::autostart::no_console;
use clawdmeter_core::buttons::{press_from_number, ButtonAction, PRESSES};
use clawdmeter_core::{Paths, Settings};
use serde::{Deserialize, Serialize};

use crate::errors::io_message;

/// A press whose script didn't run, or ended with an error.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ScriptError {
    /// The press (`clawdmeter_core::buttons::press_number`).
    pub press: usize,
    /// One line for the Device page.
    pub message: String,
}

/// The programs that can run a file, the first one found; `[]` runs the file
/// itself. `None`: not a kind of file this runs.
fn runners(path: &Path, windows: bool) -> Option<&'static [&'static [&'static str]]> {
    let ext = path.extension().and_then(|e| e.to_str()).unwrap_or_default().to_ascii_lowercase();
    Some(match (windows, ext.as_str()) {
        // Bypass is for this one file: the computer's own policy stays.
        (true, "ps1") => &[&["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File"]],
        (true, "bat" | "cmd" | "exe") => &[&[]],
        // The launcher that python.org installs, else the one on PATH.
        (true, "py") => &[&["py.exe"], &["python.exe"]],
        (true, "lnk") => &[&["explorer.exe"]],
        (true, _) => return None,
        (false, "py") => &[&["python3"]],
        (false, "sh") => &[&["sh"]],
        (false, _) => &[&[]],
    })
}

/// Whether the Device page takes this file, or why not.
pub fn check(path: &Path) -> Result<(), &'static str> {
    if runners(path, cfg!(windows)).is_none() {
        return Err("Choose a .ps1, .bat, .cmd, .exe or .py file, or a shortcut.");
    }
    // The config file reads "#" as the start of a comment.
    if path.to_string_lossy().contains('#') {
        return Err("The file's path can't contain a #.");
    }
    Ok(())
}

fn start(path: &Path, log: &Path) -> io::Result<Child> {
    if !path.is_file() {
        return Err(io::ErrorKind::NotFound.into());
    }
    let mut last = io::Error::from(io::ErrorKind::Unsupported);
    for runner in runners(path, cfg!(windows)).unwrap_or_default() {
        let mut cmd = match runner.split_first() {
            Some((program, args)) => {
                let mut c = Command::new(program);
                c.args(args).arg(path);
                c
            }
            None => Command::new(path),
        };
        if let Some(dir) = path.parent().filter(|d| !d.as_os_str().is_empty()) {
            cmd.current_dir(dir);
        }
        let out = File::create(log)?;
        cmd.stdin(Stdio::null()).stdout(out.try_clone()?).stderr(out);
        match no_console(&mut cmd).spawn() {
            Ok(child) => return Ok(child),
            Err(e) if e.kind() == io::ErrorKind::NotFound && !runner.is_empty() => {
                last = io::Error::other(format!("{} isn't installed.", runner[0].trim_end_matches(".exe")));
            }
            Err(e) => return Err(e),
        }
    }
    Err(last)
}

struct Run {
    child: Child,
    path: PathBuf,
}

/// What each press is running, and how its last run went.
pub struct Scripts {
    log_dir: PathBuf,
    runs: [Option<Run>; PRESSES],
    errors: [Option<String>; PRESSES],
}

impl Scripts {
    /// Each press's output goes to `script-<n>.log` in the state dir.
    pub fn new(paths: &Paths) -> Self {
        Scripts { log_dir: paths.state_dir.clone(), runs: Default::default(), errors: Default::default() }
    }

    fn log_file(&self, press: usize) -> PathBuf {
        self.log_dir.join(format!("script-{press}.log"))
    }

    /// The board says press `n` was made: run its file, if that press is set
    /// to run one here.
    pub fn run(&mut self, n: u8, settings: &Settings) {
        let press = usize::from(n);
        let Some((b, g)) = press_from_number(press) else { return };
        if settings.buttons.get(b, g) != ButtonAction::Script {
            log::warn!("the device asked for a script on a press that runs none here");
            return;
        }
        let Some(path) = settings.script(b, g) else {
            self.errors[press] = Some("No file chosen.".into());
            return;
        };
        self.poll();
        if self.runs[press].is_some() {
            log::info!("{} is still running; not started again", path.display());
            return;
        }
        match start(path, &self.log_file(press)) {
            Ok(child) => {
                log::info!("button: running {}", path.display());
                self.errors[press] = None;
                self.runs[press] = Some(Run { child, path: path.to_path_buf() });
            }
            Err(e) => {
                log::warn!("couldn't run {}: {e}", path.display());
                self.errors[press] = Some(format!("Didn't start. {}", io_message(&e)));
            }
        }
    }

    /// Note the runs that ended.
    pub fn poll(&mut self) {
        for press in 0..PRESSES {
            let log = self.log_file(press);
            let Some(run) = self.runs[press].as_mut() else { continue };
            let ended = match run.child.try_wait() {
                Ok(None) => continue,
                Ok(Some(status)) => Some(status),
                Err(_) => None,
            };
            // Explorer opens a shortcut and always ends with 1.
            let shortcut = run.path.extension().is_some_and(|e| e.eq_ignore_ascii_case("lnk"));
            if let Some(status) = ended.filter(|s| !s.success() && !shortcut) {
                let code = status.code().map_or_else(|| "stopped".to_owned(), |c| format!("code {c}"));
                log::warn!("{} ended with an error ({code}); see {}", run.path.display(), log.display());
                self.errors[press] = Some(format!("Ended with an error ({code}). See {}", log.display()));
            }
            self.runs[press] = None;
        }
    }

    /// The presses whose last run failed.
    pub fn errors(&self) -> Vec<ScriptError> {
        let failed = self.errors.iter().enumerate();
        failed.filter_map(|(press, e)| e.clone().map(|message| ScriptError { press, message })).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use clawdmeter_core::config::{Button, Gesture};

    #[test]
    fn each_kind_of_file_has_its_program() {
        let first = |p: &str, windows| runners(Path::new(p), windows).map(|r| r[0].first().copied());
        assert_eq!(first("a.PS1", true), Some(Some("powershell.exe")));
        assert_eq!(first("a.bat", true), Some(None), "runs itself");
        assert_eq!(first("a.exe", true), Some(None));
        assert_eq!(first("a.py", true), Some(Some("py.exe")));
        assert_eq!(first("a.lnk", true), Some(Some("explorer.exe")));
        assert_eq!(first("a.txt", true), None);
        assert_eq!(first("a", true), None);
        assert!(check(Path::new("/x/C# tools/a.sh")).is_err());
    }

    #[cfg(unix)]
    #[test]
    fn a_press_runs_only_its_own_file_and_once_at_a_time() {
        let root = std::env::temp_dir().join(format!("cm-scripts-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let paths = Paths::under(&root);
        std::fs::create_dir_all(&paths.state_dir).unwrap();
        let file = |name: &str, text: &str| {
            let p = root.join(name);
            std::fs::write(&p, text).unwrap();
            p
        };
        let slow = file("a slow one.sh", "echo ran >> ran.txt\nwhile [ ! -e go ]; do sleep 0.02; done\n");
        let bad = file("bad.sh", "echo oops >&2\nexit 3\n");
        let mut s = Settings::from_config(&Default::default(), &paths, None);
        s.buttons.set(Button::Primary, Gesture::Double, ButtonAction::Script);
        s.set_script(Button::Primary, Gesture::Double, Some(slow));
        s.buttons.set(Button::Pwr, Gesture::Hold, ButtonAction::Script);
        s.set_script(Button::Pwr, Gesture::Hold, Some(bad));
        // Chosen once, then the button was given something else.
        s.set_script(Button::Primary, Gesture::Press, Some(root.join("bad.sh")));

        let mut scripts = Scripts::new(&paths);
        let ended = |x: &mut Scripts, press: usize| {
            for _ in 0..500 {
                x.poll();
                if x.runs[press].is_none() {
                    return;
                }
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            panic!("still running");
        };
        scripts.run(0, &s);
        scripts.run(200, &s);
        assert!(scripts.runs.iter().all(Option::is_none), "only a press set to run a script");
        scripts.run(3, &s);
        scripts.run(3, &s);
        std::fs::write(root.join("go"), "").unwrap();
        ended(&mut scripts, 3);
        assert_eq!(std::fs::read_to_string(root.join("ran.txt")).unwrap(), "ran\n", "once, in its own folder");
        assert_eq!(scripts.errors(), []);

        scripts.run(8, &s);
        ended(&mut scripts, 8);
        let e = scripts.errors();
        assert_eq!(e.len(), 1);
        assert!(e[0].press == 8 && e[0].message.starts_with("Ended with an error (code 3)."), "{e:?}");
        assert_eq!(std::fs::read_to_string(paths.state_dir.join("script-8.log")).unwrap(), "oops\n");
        s.set_script(Button::Pwr, Gesture::Hold, Some(root.join("gone.sh")));
        scripts.run(8, &s);
        assert_eq!(scripts.errors()[0].message, "Didn't start. The file or folder was not found.");
        s.set_script(Button::Pwr, Gesture::Hold, None);
        scripts.run(8, &s);
        assert_eq!(scripts.errors()[0].message, "No file chosen.");
        let _ = std::fs::remove_dir_all(&root);
    }
}
