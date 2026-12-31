//! A Bambu Lab 3D printer on this network, for the device's printer pages:
//! what its reports say about the print, and the messages the board takes
//! (`firmware/src/printer.h`). Reading only: nothing here can command the
//! printer beyond asking it to repeat its state.
//!
//! * [`mqtt`]: the few MQTT packets its reports need.
//! * [`rtsp`]: its camera's RTSP answers, sign-in and H.264 packets.
//!
//! The sockets are the app crate's (`clawdmeter_app::printer`).

pub mod mqtt;
pub mod rtsp;

use std::net::Ipv4Addr;

use chrono::DateTime;
use serde_json::{json, Map, Value};

use crate::attention::to_ascii;

/// First byte of a state frame to the board: JSON follows (`PRN_OP_STATE`).
pub const OP_STATE: u8 = 0x10;
/// First byte of a piece of a camera strip (`PRN_OP_CAMERA`).
pub const OP_CAMERA: u8 = 0x11;
/// First byte of the board's answer to a strip (`PRN_CAM_ACK`).
pub const CAMERA_ACK: u8 = 0x90;
/// Bytes before a strip's data in a write (`CAM_HEADER`).
pub const CAMERA_HEADER: usize = 8;
/// Rows of a picture in one strip; the last may have fewer (`CAM_STRIP_H`).
pub const STRIP_ROWS: usize = 48;
/// Most strips in a picture (`CAM_STRIPS`).
pub const STRIPS_MAX: usize = 8;
/// Largest strip in bytes (`CAM_STRIP_MAX`).
pub const STRIP_BYTES_MAX: usize = 8192;
/// Strips the board can hold unanswered (`CAM_SLOTS`).
pub const STRIPS_AHEAD: usize = 6;
/// Marks a picture's last strip, in its number (`CAM_LAST`).
const LAST: u8 = 0x80;
/// The `prn` of firmware that speaks this protocol.
pub const PROTOCOL: u32 = 2;
/// The board keeps this many characters of a file name or a note.
const TEXT_MAX: usize = 47;

/// Where the printer is and the access code its own screen shows. The code
/// never appears in a log: `Debug` hides it.
#[derive(Clone, PartialEq, Eq)]
pub struct PrinterConfig {
    /// Its address on this network.
    pub ip: Ipv4Addr,
    /// The access code.
    pub code: String,
}

impl std::fmt::Debug for PrinterConfig {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("PrinterConfig").field("ip", &self.ip).field("code", &"(hidden)").finish()
    }
}

impl PrinterConfig {
    /// Both parts, when they can be a printer's. The code goes only to an
    /// address on a private network.
    pub fn parse(ip: &str, code: &str) -> Option<Self> {
        Some(PrinterConfig { ip: parse_ip(ip)?, code: parse_code(code)? })
    }
}

/// An address on a private network.
pub fn parse_ip(text: &str) -> Option<Ipv4Addr> {
    text.trim().parse::<Ipv4Addr>().ok().filter(|ip| ip.is_private() || ip.is_link_local())
}

/// An access code: letters and digits.
pub fn parse_code(text: &str) -> Option<String> {
    let code = text.trim();
    ((1..=32).contains(&code.len()) && code.bytes().all(|b| b.is_ascii_alphanumeric())).then(|| code.to_owned())
}

/// What the printer is doing; the numbers are the board's `PrinterStage`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Stage {
    /// This computer can't reach it.
    #[default]
    Offline = 0,
    /// Nothing to print.
    Idle = 1,
    /// Getting ready to print.
    Preparing = 2,
    /// Printing.
    Printing = 3,
    /// Paused, by someone or by itself.
    Paused = 4,
    /// The last print finished.
    Finished = 5,
    /// The last print was stopped or failed.
    Failed = 6,
}

impl Stage {
    /// `gcode_state`; one not known yet is no print.
    fn parse(s: &str) -> Self {
        match s {
            "RUNNING" => Stage::Printing,
            "PAUSE" => Stage::Paused,
            "FINISH" => Stage::Finished,
            "FAILED" => Stage::Failed,
            "PREPARE" | "SLICING" | "INIT" => Stage::Preparing,
            _ => Stage::Idle,
        }
    }

    /// For the window.
    pub fn label(self) -> &'static str {
        match self {
            Stage::Offline => "Offline",
            Stage::Idle => "Idle",
            Stage::Preparing => "Preparing",
            Stage::Printing => "Printing",
            Stage::Paused => "Paused",
            Stage::Finished => "Finished",
            Stage::Failed => "Stopped",
        }
    }
}

/// The print, put together from reports that each carry only what changed.
/// A field nobody has reported is `None`, never a zero.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Print {
    /// `None` until a report has said.
    pub stage: Option<Stage>,
    /// Percent done.
    pub pct: Option<i64>,
    /// Minutes left.
    pub mins_left: Option<i64>,
    /// Unix seconds it should end, worked out when `mins_left` last changed.
    pub ends_at: Option<i64>,
    /// Current layer.
    pub layer: Option<i64>,
    /// Layers in all.
    pub layers: Option<i64>,
    /// Nozzle, in degrees Celsius.
    pub nozzle: Option<i64>,
    /// Bed, in degrees Celsius.
    pub bed: Option<i64>,
    /// The print's name.
    pub file: Option<String>,
}

fn number(v: &Value) -> Option<i64> {
    let n = v.as_f64().or_else(|| v.as_str()?.trim().parse().ok())?;
    (n.is_finite() && n.abs() < 1e6).then(|| n.round() as i64)
}

impl Print {
    /// Take one report (the MQTT message's JSON). False when it says nothing
    /// about the print.
    pub fn merge(&mut self, report: &Value, now: i64) -> bool {
        let Some(p) = report.get("print").and_then(Value::as_object) else { return false };
        let set = |key: &str, to: &mut Option<i64>| {
            if let Some(n) = p.get(key).and_then(number) {
                *to = Some(n);
            }
        };
        if let Some(s) = p.get("gcode_state").and_then(Value::as_str) {
            self.stage = Some(Stage::parse(s));
        }
        set("mc_percent", &mut self.pct);
        set("layer_num", &mut self.layer);
        set("total_layer_num", &mut self.layers);
        set("nozzle_temper", &mut self.nozzle);
        set("bed_temper", &mut self.bed);
        let before = self.mins_left;
        set("mc_remaining_time", &mut self.mins_left);
        if self.mins_left != before {
            self.ends_at = self.mins_left.map(|m| now + m * 60);
        }
        if let Some(s) = p.get("subtask_name").and_then(Value::as_str) {
            let name = s.trim_end_matches(".3mf").trim_end_matches(".gcode");
            self.file = Some(name.to_owned()).filter(|n| !n.is_empty());
        }
        true
    }
}

/// The time of day on the board's print page.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EndClock {
    /// This computer's offset from UTC.
    pub utc_offset_secs: i64,
    /// "4:20 PM" rather than "16:20".
    pub twelve_hour: bool,
}

/// The state frame for the board. `print` is `None` while the printer can't
/// be reached, `note` why, or why there is no camera picture.
pub fn state_frame(print: Option<&Print>, note: Option<&str>, clock: EndClock) -> Vec<u8> {
    let mut m = Map::new();
    m.insert("on".into(), json!(1));
    let stage = print.map_or(Stage::Offline, |p| p.stage.unwrap_or(Stage::Idle));
    m.insert("st".into(), json!(stage as u8));
    let text = |s: &str| to_ascii(s, TEXT_MAX);
    if let Some(p) = print {
        let numbers = [
            ("pc", p.pct.map(|n| n.clamp(0, 100))),
            ("rm", p.mins_left.map(|n| n.clamp(0, 60_000))),
            ("la", p.layer.map(|n| n.clamp(0, 30_000))),
            ("lt", p.layers.map(|n| n.clamp(0, 30_000))),
            ("nz", p.nozzle.map(|n| n.clamp(0, 999))),
            ("bd", p.bed.map(|n| n.clamp(0, 999))),
        ];
        for (key, n) in numbers {
            if let Some(n) = n {
                m.insert(key.into(), json!(n));
            }
        }
        let format = if clock.twelve_hour { "%-I:%M %p" } else { "%H:%M" };
        if let Some(t) = p.ends_at.and_then(|t| DateTime::from_timestamp(t + clock.utc_offset_secs, 0)) {
            m.insert("en".into(), json!(t.format(format).to_string()));
        }
        if let Some(f) = &p.file {
            m.insert("fi".into(), json!(text(f)));
        }
    }
    if let Some(n) = note {
        m.insert("no".into(), json!(text(n)));
    }
    frame(&Value::Object(m))
}

/// The state frame that takes the printer pages away: none is set up.
pub fn no_printer_frame() -> Vec<u8> {
    frame(&json!({ "on": 0 }))
}

fn frame(v: &Value) -> Vec<u8> {
    let mut f = vec![OP_STATE];
    f.extend(v.to_string().bytes());
    f
}

/// The picture the board asks for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CameraAsk {
    /// Pixels across.
    pub width: usize,
    /// Pixels down.
    pub height: usize,
    /// The link's ATT MTU, as the board sees it.
    pub mtu: u16,
}

impl CameraAsk {
    /// TX `{"cam":[w,h,mtu]}`, or `{"cam":0}` for no more pictures (the inner
    /// `None`). `None` when it isn't this message.
    pub fn parse(value: &[u8]) -> Option<Option<Self>> {
        let v: Value = serde_json::from_slice(value).ok()?;
        let cam = v.get("cam")?;
        if cam.as_i64() == Some(0) {
            return Some(None);
        }
        let at = |i: usize| cam.get(i).and_then(Value::as_u64);
        let (width, height) = (at(0)? as usize, at(1)? as usize);
        let fits = (16..=1024).contains(&width) && (16..=STRIP_ROWS * STRIPS_MAX).contains(&height);
        fits.then(|| Some(CameraAsk { width, height, mtu: at(2).unwrap_or(23).clamp(23, 517) as u16 }))
    }
}

/// A strip on its way to the board.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Strip {
    /// Which one, from the top.
    pub index: u8,
    /// Its JPEG.
    pub jpeg: Vec<u8>,
}

/// What changed in a camera picture since the one before.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Picture {
    /// Strips in the whole picture.
    pub strips: u8,
    /// Those to send, at least one.
    pub changed: Vec<Strip>,
}

/// One strip cut into writes for a link of this MTU; `last` of its picture. A write without
/// response takes the MTU less 3 bytes, and an attribute at most 512.
pub fn strip_writes(frame: u8, strip: &Strip, last: bool, strips: u8, mtu: u16) -> Vec<Vec<u8>> {
    let data = &strip.jpeg;
    let number = strip.index | if last { LAST } else { 0 };
    let room = usize::from(mtu).saturating_sub(3).clamp(CAMERA_HEADER + 1, 512) - CAMERA_HEADER;
    data.chunks(room)
        .enumerate()
        .map(|(i, piece)| {
            let mut w = vec![OP_CAMERA, frame, number, strips];
            w.extend(((i * room) as u16).to_le_bytes());
            w.extend((data.len() as u16).to_le_bytes());
            w.extend(piece);
            w
        })
        .collect()
}

/// The subject's common name in an X.509 certificate (DER): the printer's
/// serial number, which its MQTT topics carry.
pub fn certificate_name(der: &[u8]) -> Option<String> {
    /// Tag, contents and what follows.
    fn item(d: &[u8]) -> Option<(u8, &[u8], &[u8])> {
        let (&tag, rest) = d.split_first()?;
        let (&n, mut rest) = rest.split_first()?;
        let mut len = usize::from(n);
        if n & 0x80 != 0 {
            let count = usize::from(n & 0x7f);
            if !(1..=3).contains(&count) || rest.len() < count {
                return None;
            }
            len = rest[..count].iter().fold(0, |a, b| a << 8 | usize::from(*b));
            rest = &rest[count..];
        }
        (rest.len() >= len).then(|| (tag, &rest[..len], &rest[len..]))
    }
    let (_, certificate, _) = item(der)?;
    let (_, mut tbs, _) = item(certificate)?;
    if item(tbs)?.0 == 0xa0 {
        tbs = item(tbs)?.2; // the version; a v1 certificate has none
    }
    for _ in 0..4 {
        tbs = item(tbs)?.2; // serial number, algorithm, issuer, validity
    }
    let (_, mut subject, _) = item(tbs)?;
    while let Some((_, set, rest)) = item(subject) {
        subject = rest;
        let (_, pair, _) = item(set)?;
        let (_, oid, value) = item(pair)?;
        if oid == [0x55, 0x04, 0x03] {
            let name = std::str::from_utf8(item(value)?.1).ok()?;
            let plain = !name.is_empty() && name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_');
            return plain.then(|| name.to_owned());
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    const UTC: EndClock = EndClock { utc_offset_secs: 0, twelve_hour: false };

    fn sent(f: &[u8]) -> Value {
        assert_eq!(f[0], OP_STATE);
        assert!(f.len() <= 500, "{} bytes", f.len());
        serde_json::from_slice(&f[1..]).unwrap()
    }

    #[test]
    fn the_code_stays_out_of_debug_and_off_the_internet() {
        let c = PrinterConfig::parse(" 192.168.1.50 ", "SECRET99").unwrap();
        assert!(!format!("{c:?}").contains("SECRET99"));
        assert_eq!(PrinterConfig::parse("8.8.8.8", "SECRET99"), None);
        assert_eq!(PrinterConfig::parse("printer.local", "SECRET99"), None);
        assert_eq!(PrinterConfig::parse("192.168.1.50", "a b"), None);
        assert_eq!(PrinterConfig::parse("192.168.1.50", ""), None);
    }

    #[test]
    fn reports_add_up() {
        let mut p = Print::default();
        let full = json!({"print": {"gcode_state": "RUNNING", "mc_percent": 41, "mc_remaining_time": 90,
            "layer_num": 12, "total_layer_num": 90, "nozzle_temper": 219.6, "bed_temper": "55",
            "subtask_name": "Pièce.gcode.3mf"}});
        assert!(p.merge(&full, 1000));
        assert!(p.merge(&json!({"print": {"mc_percent": 42}}), 1060));
        assert!(!p.merge(&json!({"info": {}}), 1060));
        assert_eq!((p.stage, p.pct, p.nozzle, p.bed), (Some(Stage::Printing), Some(42), Some(220), Some(55)));
        assert_eq!(p.ends_at, Some(1000 + 5400), "a report without the time doesn't move the end");
        let v = sent(&state_frame(Some(&p), None, UTC));
        assert_eq!(v["fi"], "Piece");
        assert_eq!((&v["st"], &v["pc"], &v["la"], &v["lt"]), (&json!(3), &json!(42), &json!(12), &json!(90)));
        assert_eq!(v["en"], "01:46");
        let v = sent(&state_frame(Some(&p), None, EndClock { utc_offset_secs: 12 * 3600, twelve_hour: true }));
        assert_eq!(v["en"], "1:46 PM");
    }

    #[test]
    fn unknown_is_left_out_not_zero() {
        let v = sent(&state_frame(Some(&Print::default()), None, UTC));
        assert_eq!(v, json!({"on": 1, "st": 1}));
        let v = sent(&state_frame(None, Some("Not reachable"), UTC));
        assert_eq!(v, json!({"on": 1, "st": 0, "no": "Not reachable"}));
        assert_eq!(sent(&no_printer_frame()), json!({"on": 0}));
    }

    #[test]
    fn the_longest_state_fits_a_write() {
        let p = Print {
            stage: Some(Stage::Printing),
            pct: Some(100),
            mins_left: Some(i64::from(i32::MAX)),
            ends_at: Some(2_000_000_000),
            layer: Some(99_999),
            layers: Some(99_999),
            nozzle: Some(9999),
            bed: Some(9999),
            file: Some("\"\\".repeat(200)),
        };
        sent(&state_frame(Some(&p), Some(&"\"".repeat(200)), EndClock { utc_offset_secs: 0, twelve_hour: true }));
    }

    #[test]
    fn camera_asks() {
        let ask = CameraAsk { width: 480, height: 352, mtu: 512 };
        assert_eq!(CameraAsk::parse(br#"{"cam":[480,352,512]}"#), Some(Some(ask)));
        assert_eq!(CameraAsk::parse(br#"{"cam":0}"#), Some(None));
        assert_eq!(CameraAsk::parse(br#"{"cam":[90000,352,512]}"#), None);
        assert_eq!(CameraAsk::parse(br#"{"dismiss":true}"#), None);
    }

    #[test]
    fn strips_are_cut_to_the_link() {
        let data: Vec<u8> = (0..1200u32).map(|i| i as u8).collect();
        let strip = Strip { index: 1, jpeg: data.clone() };
        let w = strip_writes(7, &strip, false, 4, 517);
        assert!(w.iter().all(|w| w.len() <= 512));
        assert_eq!(&w[1][..8], &[OP_CAMERA, 7, 1, 4, 0xf8, 0x01, 0xb0, 0x04]);
        let joined: Vec<u8> = w.iter().flat_map(|w| w[CAMERA_HEADER..].to_vec()).collect();
        assert_eq!(joined, data);
        assert!(strip_writes(0, &strip, true, 1, 23).iter().all(|w| w.len() <= 20 && w[2] == 0x81));
    }

    /// The constants are the firmware's.
    #[test]
    fn numbers_match_the_firmware() {
        let h = include_str!("../../../../../firmware/src/printer.h");
        for (name, value) in [
            ("PRN_OP_STATE", format!("0x{OP_STATE:02x}")),
            ("PRN_OP_CAMERA", format!("0x{OP_CAMERA:02x}")),
            ("PRN_CAM_ACK", format!("0x{CAMERA_ACK:02x}")),
            ("CAM_HEADER", CAMERA_HEADER.to_string()),
            ("CAM_STRIP_H", STRIP_ROWS.to_string()),
            ("CAM_STRIPS", STRIPS_MAX.to_string()),
            ("CAM_SLOTS", STRIPS_AHEAD.to_string()),
            ("CAM_LAST", format!("0x{LAST:02x}")),
            ("CAM_STRIP_MAX", STRIP_BYTES_MAX.to_string()),
        ] {
            let line = h.lines().find(|l| l.split_whitespace().nth(1) == Some(name)).expect(name);
            assert_eq!(line.split_whitespace().nth(2), Some(value.as_str()), "{name}");
        }
    }

    #[test]
    fn the_serial_is_the_subjects_name_not_the_issuers() {
        fn tlv(tag: u8, body: &[u8]) -> Vec<u8> {
            let mut v = vec![tag];
            if body.len() > 127 {
                v.extend([0x82, (body.len() >> 8) as u8]);
            }
            v.push(body.len() as u8);
            v.extend(body);
            v
        }
        let name = |s: &str| {
            let pair = [tlv(6, &[0x55, 4, 3]), tlv(12, s.as_bytes())].concat();
            tlv(0x30, &tlv(0x31, &tlv(0x30, &pair)))
        };
        let tbs = [
            tlv(0xa0, &tlv(2, &[2])),
            tlv(2, &[9; 20]),
            tlv(0x30, &[]),
            name("BBL CA"),
            tlv(0x30, &[0; 90]),
            name("22E8AJ000000001"),
            tlv(0x30, &[0; 200]),
        ]
        .concat();
        let der = tlv(0x30, &tlv(0x30, &tbs));
        assert_eq!(certificate_name(&der).as_deref(), Some("22E8AJ000000001"));
        assert_eq!(certificate_name(&der[..60]), None);
        assert_eq!(certificate_name(&[]), None);
    }
}
