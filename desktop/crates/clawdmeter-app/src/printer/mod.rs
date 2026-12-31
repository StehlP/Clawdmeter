//! Follows a Bambu Lab printer on this network for the device's printer
//! pages (`clawdmeter_core::printer` reads its messages). Off until the
//! Device page has its address and access code.
//!
//! [`Printer`] belongs to the daemon loop. Its reports come in on a thread
//! of their own ([`reports`]); its camera is read on another ([`camera`]),
//! and only while the board shows the camera page.

mod camera;
mod reports;
mod tls;

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::{Duration, Instant};

use clawdmeter_ble::{CameraSender, DeviceLink};
use clawdmeter_core::printer::{self, CameraAsk, EndClock, Print, PrinterConfig, Stage};
use serde::{Deserialize, Serialize};
use tokio::task::JoinHandle;

/// The board asks again every 3 s while its camera page shows; without that
/// this long, stop (s).
const ASK_LASTS: i64 = 10;
/// A state that only drifted (temperatures, layers) is sent this often (s).
const DRIFT_EVERY: i64 = 3;
/// The same state is sent again this often, for a board that restarted (s).
const REPEAT_EVERY: i64 = 30;
/// A dropped connection shows as offline after this long (s).
const GRACE: i64 = 20;

/// Where the printer listens. The ports are fixed on every printer.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Endpoint {
    /// Address and access code.
    pub config: PrinterConfig,
    /// MQTT over TLS.
    pub mqtt_port: u16,
    /// RTSP over TLS.
    pub camera_port: u16,
}

impl From<PrinterConfig> for Endpoint {
    fn from(config: PrinterConfig) -> Self {
        Endpoint { config, mqtt_port: 8883, camera_port: 322 }
    }
}

/// Why the printer or its camera can't be read, in the board's words too.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Problem {
    /// Nothing answers at that address.
    Unreachable,
    /// It answers, but not on this port.
    Closed,
    /// It refused the access code.
    Code,
    /// The connection broke or made no sense.
    Broken,
}

impl Problem {
    fn text(self) -> &'static str {
        match self {
            Problem::Unreachable => "Not reachable",
            Problem::Closed => "Not a printer in LAN mode",
            Problem::Code => "Wrong access code",
            Problem::Broken => "Connection lost",
        }
    }

    fn camera_text(self) -> &'static str {
        match self {
            Problem::Closed => "Turn on LAN Mode Liveview",
            Problem::Code => "Wrong access code",
            Problem::Unreachable | Problem::Broken => "The camera isn't answering",
        }
    }
}

/// What the threads found out.
#[derive(Debug, Default)]
struct Shared {
    print: Print,
    /// Signed in to its reports now.
    connected: bool,
    /// Unix seconds of its last message.
    heard_at: i64,
    problem: Option<Problem>,
    camera_problem: Option<Problem>,
}

type SharedState = Arc<Mutex<Shared>>;

fn lock(s: &SharedState) -> MutexGuard<'_, Shared> {
    s.lock().unwrap_or_else(|e| e.into_inner())
}

/// Tells a thread to end when dropped.
#[derive(Debug)]
struct Stop(Arc<AtomicBool>);

impl Drop for Stop {
    fn drop(&mut self) {
        self.0.store(true, Ordering::Relaxed);
    }
}

/// Wait, but not past a stop.
fn pause(stop: &AtomicBool, secs: u64) {
    for _ in 0..secs * 5 {
        if stop.load(Ordering::Relaxed) {
            return;
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}

/// The printer as the window's Device page tells it.
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub struct PrinterStatus {
    /// Its reports are coming in.
    pub connected: bool,
    /// "Printing 62%", or why there is no connection.
    pub text: String,
}

/// The camera being shown.
struct Camera {
    ask: CameraAsk,
    _stop: Stop,
    task: JoinHandle<()>,
}

impl Drop for Camera {
    fn drop(&mut self) {
        self.task.abort();
    }
}

/// The printer the settings name, if any.
#[derive(Default)]
pub struct Printer {
    endpoint: Option<Endpoint>,
    shared: SharedState,
    reports: Option<Stop>,
    camera: Option<Camera>,
    asked: Option<(CameraAsk, i64)>,
    /// The last state frame this board took, and when.
    sent: Option<(Vec<u8>, i64)>,
}

impl Printer {
    /// Follow the printer in the settings, or none.
    pub fn configure(&mut self, config: Option<&PrinterConfig>) {
        if self.endpoint.as_ref().map(|e| &e.config) != config {
            self.follow(config.cloned().map(Endpoint::from));
        }
    }

    /// [`Printer::configure`] with its ports given (tests).
    pub fn follow(&mut self, endpoint: Option<Endpoint>) {
        self.camera = None;
        self.reports = None;
        // The old threads keep the old state until they end.
        self.shared = SharedState::default();
        self.sent = None;
        self.endpoint = endpoint;
        if let Some(e) = &self.endpoint {
            log::info!("following the printer at {}", e.config.ip);
            let stop = Arc::new(AtomicBool::new(false));
            let (e, shared, s) = (e.clone(), self.shared.clone(), stop.clone());
            let thread =
                std::thread::Builder::new().name("printer".into()).spawn(move || reports::follow(&e, &shared, &s));
            match thread {
                Ok(_) => self.reports = Some(Stop(stop)),
                Err(e) => log::warn!("couldn't follow the printer: {e}"),
            }
        }
    }

    /// The board shows its camera page (or left it).
    pub fn on_camera_ask(&mut self, ask: Option<CameraAsk>, now: i64) {
        self.asked = ask.map(|a| (a, now));
        if ask.is_none() {
            // It forgets its picture; the next stream starts with a whole one.
            self.camera = None;
        }
    }

    /// For the window; `None` with no printer set.
    pub fn status(&self, now: i64) -> Option<PrinterStatus> {
        self.endpoint.as_ref()?;
        let s = lock(&self.shared);
        let known = s.known(now);
        Some(PrinterStatus {
            connected: known.is_some(),
            text: match (known, s.problem) {
                (Some(p), _) => match (p.stage.unwrap_or(Stage::Idle), p.pct) {
                    (stage @ (Stage::Printing | Stage::Paused), Some(pct)) => format!("{} · {pct}%", stage.label()),
                    (stage, _) => stage.label().to_owned(),
                },
                (None, Some(p)) => p.text().to_owned(),
                (None, None) => "Connecting…".to_owned(),
            },
        })
    }

    /// The state frame the board should have now.
    pub fn frame(&self, now: i64, clock: EndClock) -> Vec<u8> {
        if self.endpoint.is_none() {
            return printer::no_printer_frame();
        }
        let s = lock(&self.shared);
        let print = s.known(now);
        let note = match (print, s.problem) {
            (None, p) => Some(p.map_or("Connecting", Problem::text)),
            (Some(_), _) => s.camera_problem.map(Problem::camera_text),
        };
        printer::state_frame(print, note, clock)
    }

    /// One daemon tick. `link` is `None` while there is no board to talk to:
    /// not connected, busy with an update, or firmware without these pages.
    pub async fn tick(&mut self, link: Option<&DeviceLink>, now: i64, clock: EndClock) {
        let Some(link) = link else {
            self.camera = None;
            self.asked = None;
            self.sent = None;
            return;
        };
        let ask = self.asked.filter(|(_, at)| now - at <= ASK_LASTS).map(|(a, _)| a);
        self.run_camera(link, ask);
        let frame = self.frame(now, clock);
        let due = match &self.sent {
            None => true,
            Some((f, at)) if *f == frame => now - at >= REPEAT_EVERY,
            Some((_, at)) => now - at >= DRIFT_EVERY,
        };
        if due {
            match link.write_printer(&frame).await {
                Ok(()) => self.sent = Some((frame, now)),
                Err(e) => log::debug!("printer state not sent: {e}"),
            }
        }
    }

    fn run_camera(&mut self, link: &DeviceLink, ask: Option<CameraAsk>) {
        let (Some(endpoint), Some(ask)) = (&self.endpoint, ask) else {
            if self.camera.take().is_some() {
                log::info!("camera page left; stream closed");
            }
            return;
        };
        if self.camera.as_ref().is_some_and(|c| c.ask == ask && !c.task.is_finished()) {
            return;
        }
        self.camera = None;
        let Some(sender) = link.camera(ask.mtu) else { return };
        log::info!("camera page shown: {}x{}, mtu {}", ask.width, ask.height, ask.mtu);
        lock(&self.shared).camera_problem = None;
        let stop = Arc::new(AtomicBool::new(false));
        let view = Arc::new(camera::View::default());
        let (e, shared, v, s) = (endpoint.clone(), self.shared.clone(), view.clone(), stop.clone());
        let thread = std::thread::Builder::new()
            .name("printer-camera".into())
            .spawn(move || camera::run(&e, ask, &shared, &v, &s));
        if let Err(e) = thread {
            log::warn!("couldn't read the camera: {e}");
            return;
        }
        let task = tokio::spawn(send_pictures(sender, view));
        self.camera = Some(Camera { ask, _stop: Stop(stop), task });
    }
}

impl Shared {
    /// The print, while what is known of it is current.
    fn known(&self, now: i64) -> Option<&Print> {
        (self.heard_at > 0 && (self.connected || now - self.heard_at <= GRACE)).then_some(&self.print)
    }
}

/// Send the newest picture, again and again, as fast as the board takes them.
async fn send_pictures(mut sender: CameraSender, view: Arc<camera::View>) {
    let mut frame = 0u8;
    loop {
        // Mostly asked for already, while the last one went out.
        view.want();
        let asked = Instant::now();
        let picture = loop {
            if let Some(p) = view.take() {
                break p;
            }
            tokio::time::sleep(Duration::from_millis(5)).await;
        };
        sender.waited(asked.elapsed());
        frame = frame.wrapping_add(1);
        match sender.send(frame, &picture, || view.want()).await {
            Ok(true) => {}
            Ok(false) => view.start_over(),
            Err(e) => {
                log::debug!("camera picture not sent: {e}");
                view.start_over();
                tokio::time::sleep(Duration::from_secs(1)).await;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CLOCK: EndClock = EndClock { utc_offset_secs: 0, twelve_hour: false };

    fn text(f: &[u8]) -> String {
        String::from_utf8(f[1..].to_vec()).unwrap()
    }

    #[test]
    fn no_printer_until_one_is_set() {
        let p = Printer::default();
        assert_eq!(p.status(0), None);
        assert_eq!(text(&p.frame(0, CLOCK)), r#"{"on":0}"#);
    }

    /// Reads a printer (or a stand-in for one) at 127.0.0.1 for 15 s, from
    /// the ports in `PRINTER_MQTT` and `PRINTER_CAMERA` with the code in
    /// `PRINTER_CODE`, and saves the pictures' strips in `PRINTER_OUT`.
    #[test]
    #[ignore = "needs a printer"]
    fn reads_a_printer() {
        let var = |k: &str| std::env::var(k).expect(k);
        let config = PrinterConfig { ip: std::net::Ipv4Addr::LOCALHOST, code: var("PRINTER_CODE") };
        let port = |k: &str| var(k).parse().expect(k);
        let e = Endpoint { config, mqtt_port: port("PRINTER_MQTT"), camera_port: port("PRINTER_CAMERA") };
        let mut p = Printer::default();
        p.follow(Some(e.clone()));
        let (view, stop) = (Arc::new(camera::View::default()), Arc::new(AtomicBool::new(false)));
        let ask = CameraAsk { width: 480, height: 352, mtu: 517 };
        let (v, s, shared) = (view.clone(), stop.clone(), p.shared.clone());
        let t = std::thread::spawn(move || camera::run(&e, ask, &shared, &v, &s));
        let (start, mut n) = (std::time::Instant::now(), 0);
        let mut last = Vec::new();
        while start.elapsed() < Duration::from_secs(15) {
            view.want();
            std::thread::sleep(Duration::from_millis(100));
            if let Some(p) = view.take() {
                n += 1;
                for s in &p.changed {
                    std::fs::write(format!("{}/{}.jpg", var("PRINTER_OUT"), s.index), &s.jpeg).unwrap();
                }
            }
            let f = text(&p.frame(clawdmeter_core::unix_now(), CLOCK));
            if last.last() != Some(&f) {
                println!("{:.1} {f}", start.elapsed().as_secs_f32());
                last.push(f);
            }
        }
        println!("{n} pictures, {:?}", p.status(clawdmeter_core::unix_now()));
        let ending = std::time::Instant::now();
        stop.store(true, Ordering::Relaxed);
        t.join().unwrap();
        println!("stopped in {:?}", ending.elapsed());
    }

    #[test]
    fn a_short_drop_keeps_the_print_and_a_long_one_says_why() {
        let config = PrinterConfig::parse("192.168.1.50", "SECRET99").unwrap();
        // No thread: only what one would have found.
        let p = Printer { endpoint: Some(config.into()), ..Default::default() };
        assert_eq!(p.status(100).unwrap().text, "Connecting…");
        {
            let mut s = lock(&p.shared);
            s.print.stage = Some(Stage::Printing);
            s.print.pct = Some(62);
            s.heard_at = 100;
            s.connected = true;
        }
        assert_eq!(p.status(500).unwrap(), PrinterStatus { connected: true, text: "Printing · 62%".into() });
        {
            let mut s = lock(&p.shared);
            s.connected = false;
            s.problem = Some(Problem::Unreachable);
        }
        assert!(text(&p.frame(110, CLOCK)).contains("\"pc\":62"));
        assert_eq!(text(&p.frame(200, CLOCK)), r#"{"on":1,"st":0,"no":"Not reachable"}"#);
        assert_eq!(p.status(200).unwrap(), PrinterStatus { connected: false, text: "Not reachable".into() });
    }
}
