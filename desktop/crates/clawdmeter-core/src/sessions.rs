//! The Claude Code sessions under way, for the device's sessions page.
//!
//! The hook keeps one small file per session ([`Record`]): what it did last,
//! its folder and where it runs, never a prompt or a tool call. [`Tracker`]
//! turns them into the frame the board draws its planets from
//! (`firmware/src/sessions.h`), and gives each session the number a tap on
//! its planet sends back.

use serde::{Deserialize, Serialize};
use serde_json::json;

use crate::attention::{to_ascii, AlertKind};
use crate::events::HookKind;

/// First byte of the frame; JSON follows (`SES_OP`).
pub const OP: u8 = 0x12;
/// The `ssn` of firmware that has the page.
pub const PROTOCOL: u32 = 1;
/// Planets at most (`SES_MAX`).
pub const MAX: usize = 8;
/// A name's letters at most (`SES_NAME`).
pub const NAME_MAX: usize = 10;

/// A session silent this long is over: Claude Code doesn't say when one closes.
const DONE_LASTS: i64 = 30 * 60;
/// A single command can run this long without a word.
const WORKING_LASTS: i64 = 60 * 60;
/// Nobody may be there to answer.
const WAITING_LASTS: i64 = 2 * 60 * 60;

/// What a session is doing; the numbers are the frame's (`SesState`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum State {
    /// It needs an answer.
    Waiting = 0,
    /// Claude is at it.
    Working = 1,
    /// Its turn is over.
    Done = 2,
}

/// One session's file, `<state>/sessions/<session id>.json`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Record {
    /// Unix seconds of its last event.
    pub t: i64,
    /// That event's name.
    pub e: String,
    /// The alert kind, for the events that ask for something.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub k: Option<String>,
    /// The project's folder.
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub d: String,
    /// The Claude app's own id for it (`local_…`), when it runs there.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub h: Option<String>,
    /// The process Claude Code runs in, elsewhere.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub p: Option<u32>,
}

impl Record {
    /// What it is doing; `None` once it has been silent for too long.
    pub fn state(&self, now: i64) -> Option<State> {
        let state = match (HookKind::parse(&self.e), AlertKind::parse(self.k.as_deref())) {
            (HookKind::Stop, _) | (HookKind::Notification, AlertKind::Idle | AlertKind::Done) => State::Done,
            (HookKind::Notification | HookKind::PreToolUse, _) => State::Waiting,
            _ => State::Working,
        };
        let lasts = match state {
            State::Waiting => WAITING_LASTS,
            State::Working => WORKING_LASTS,
            State::Done => DONE_LASTS,
        };
        (now - self.t < lasts).then_some(state)
    }

    /// The link that opens it in the Claude app.
    pub fn link(&self) -> Option<String> {
        let id = self.h.as_deref()?;
        let rest = id.strip_prefix("local_")?;
        let plain = (1..=64).contains(&rest.len()) && rest.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-');
        plain.then(|| format!("claude://claude.ai/epitaxy/{id}"))
    }

    /// The folder's own name in the board's capitals.
    fn name(&self) -> String {
        let last = self.d.trim_end_matches(['/', '\\']).rsplit(['/', '\\']).next().unwrap_or_default();
        to_ascii(last, 64).to_ascii_uppercase()
    }
}

fn cut(name: &str) -> &str {
    let end = name.char_indices().nth(NAME_MAX).map_or(name.len(), |(i, _)| i);
    name[..end].trim_end_matches(|c: char| !c.is_ascii_alphanumeric())
}

#[derive(Debug, Clone)]
struct Known {
    session: String,
    /// 1-255: what a tap sends back.
    id: u8,
    /// Which planet it has while it is shown.
    look: Option<u8>,
}

/// Which session is which planet.
#[derive(Debug, Default)]
pub struct Tracker {
    /// Oldest first.
    known: Vec<Known>,
    last_id: u8,
}

impl Tracker {
    /// The frame for these sessions, `(session id, record)`. `names`: write
    /// the projects' names.
    pub fn frame(&mut self, records: &[(String, Record)], names: bool, now: i64) -> Vec<u8> {
        let mut live: Vec<(&String, &Record, State)> =
            records.iter().filter_map(|(s, r)| Some((s, r, r.state(now)?))).collect();
        live.sort_by(|a, b| a.0.cmp(b.0));
        self.known.retain(|k| live.iter().any(|(s, ..)| **s == k.session));
        for (s, ..) in &live {
            if !self.known.iter().any(|k| k.session == **s) {
                let id = self.free_id();
                self.known.push(Known { session: (*s).clone(), id, look: None });
            }
        }
        let of = |k: &Known| live.iter().find(|(s, ..)| **s == k.session).expect("kept above");
        // The oldest eight, but one that waits for you always has its planet.
        let mut order: Vec<usize> = (0..self.known.len()).collect();
        order.sort_by_key(|&i| (of(&self.known[i]).2 != State::Waiting, i));
        let mut shown = order;
        let more = shown.len().saturating_sub(MAX);
        shown.truncate(MAX);
        shown.sort_unstable();
        for (i, k) in self.known.iter_mut().enumerate() {
            if !shown.contains(&i) {
                k.look = None;
            }
        }
        for &i in &shown {
            if self.known[i].look.is_none() {
                self.known[i].look = (0..MAX as u8).find(|l| self.known.iter().all(|k| k.look != Some(*l)));
            }
        }
        let rows: Vec<_> = shown
            .iter()
            .map(|&i| {
                let k = &self.known[i];
                let (_, r, state) = of(k);
                // Two in one folder are told apart by a number.
                let twins: Vec<usize> = shown.iter().copied().filter(|&j| of(&self.known[j]).1.d == r.d).collect();
                let number = if twins.len() > 1 { twins.iter().position(|&j| j == i).map_or(0, |p| p + 1) } else { 0 };
                let name = r.name();
                json!([k.id, k.look, *state as u8, if names { cut(&name) } else { "" }, if names { number } else { 0 }])
            })
            .collect();
        let mut f = vec![OP];
        f.extend(json!({ "s": rows, "m": more }).to_string().bytes());
        f
    }

    /// The session a tap's number stands for.
    pub fn session(&self, id: u8) -> Option<&str> {
        self.known.iter().find(|k| k.id == id).map(|k| k.session.as_str())
    }

    fn free_id(&mut self) -> u8 {
        loop {
            self.last_id = self.last_id.checked_add(1).unwrap_or(1);
            if self.known.iter().all(|k| k.id != self.last_id) || self.known.len() >= 255 {
                return self.last_id;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NOW: i64 = 1_800_000_000;

    fn rec(e: &str, k: Option<&str>, d: &str) -> Record {
        Record { t: NOW, e: e.into(), k: k.map(Into::into), d: d.into(), ..Record::default() }
    }

    fn all(list: &[(&str, Record)]) -> Vec<(String, Record)> {
        list.iter().map(|(s, r)| ((*s).to_owned(), r.clone())).collect()
    }

    fn text(f: &[u8]) -> &str {
        assert_eq!(f[0], OP);
        std::str::from_utf8(&f[1..]).unwrap()
    }

    #[test]
    fn states() {
        let s = |e, k| rec(e, k, "").state(NOW + 60);
        assert_eq!(s("UserPromptSubmit", None), Some(State::Working));
        assert_eq!(s("PostToolUse", None), Some(State::Working));
        assert_eq!(s("Stop", None), Some(State::Done));
        assert_eq!(s("Notification", Some("permission")), Some(State::Waiting));
        assert_eq!(s("Notification", Some("idle")), Some(State::Done), "only your next prompt is missing");
        assert_eq!(s("PreToolUse", Some("question")), Some(State::Waiting));
        assert_eq!(rec("Stop", None, "").state(NOW + DONE_LASTS), None, "over");
        assert_eq!(rec("PostToolUse", None, "").state(NOW + DONE_LASTS), Some(State::Working));
    }

    #[test]
    fn planets_keep_their_number_and_look() {
        let mut t = Tracker::default();
        let a = rec("Stop", None, r"C:\Users\me\Clawdmeter-main");
        let b = rec("PostToolUse", None, "/home/me/Été 3D/");
        assert_eq!(text(&t.frame(&[], true, NOW)), r#"{"s":[],"m":0}"#);
        assert_eq!(text(&t.frame(&all(&[("a", a.clone())]), true, NOW)), r#"{"s":[[1,0,2,"CLAWDMETER",0]],"m":0}"#);
        let two = text(&t.frame(&all(&[("0", b.clone()), ("a", a)]), true, NOW)).to_owned();
        assert!(two.starts_with(r#"{"s":[[1,0,2,"CLAWDMETER",0],[2,1,1,""#), "{two}");
        // The first one closes: the other stays what it was, the next takes the free planet.
        let f = t.frame(&all(&[("0", b.clone()), ("z", b)]), false, NOW);
        assert_eq!(text(&f), r#"{"s":[[2,1,1,"",0],[3,0,1,"",0]],"m":0}"#, "names hidden");
        assert_eq!((t.session(2), t.session(3), t.session(1)), (Some("0"), Some("z"), None));
    }

    #[test]
    fn one_folder_twice_is_numbered() {
        let mut t = Tracker::default();
        let r = rec("Stop", None, "/w/site-web");
        let f = t.frame(&all(&[("a", r.clone()), ("b", r)]), true, NOW);
        assert_eq!(text(&f), r#"{"s":[[1,0,2,"SITE-WEB",1],[2,1,2,"SITE-WEB",2]],"m":0}"#);
        assert_eq!(cut("APP-MOBIL-E"), "APP-MOBIL", "no loose hyphen");
    }

    #[test]
    fn more_than_eight_shows_the_ones_that_wait() {
        let mut t = Tracker::default();
        let mut list: Vec<(String, Record)> =
            (0..10).map(|i| (format!("s{i}"), rec("PostToolUse", None, "/a-long-project-name"))).collect();
        t.frame(&list, true, NOW);
        list[9].1 = rec("PreToolUse", Some("question"), "/x");
        let f = t.frame(&list, true, NOW);
        assert!(text(&f).contains(r#"[10,7,0,"X",0]"#) && text(&f).ends_with(r#""m":2}"#), "{}", text(&f));
        assert!(!text(&f).contains("[8,"), "the youngest that doesn't wait gave up its place");
        assert!(f.len() <= 500, "{}", f.len());
    }

    #[test]
    fn only_the_apps_own_ids_make_a_link() {
        let link = |h: &str| Record { h: Some(h.into()), ..Record::default() }.link();
        assert_eq!(link("local_59b4-aF").as_deref(), Some("claude://claude.ai/epitaxy/local_59b4-aF"));
        for bad in ["", "local_", "59b4", "local_a/../b", "local_a&b", "local_a b"] {
            assert_eq!(link(bad), None, "{bad}");
        }
        assert_eq!(Record::default().link(), None);
    }

    #[test]
    fn numbers_match_the_firmware() {
        let h = include_str!("../../../../firmware/src/sessions.h");
        for (name, value) in
            [("SES_OP", format!("0x{OP:02x}")), ("SES_MAX", MAX.to_string()), ("SES_NAME", NAME_MAX.to_string())]
        {
            let line = h.lines().find(|l| l.split_whitespace().nth(1) == Some(name)).expect(name);
            assert_eq!(line.split_whitespace().nth(2), Some(value.as_str()), "{name}");
        }
    }
}
