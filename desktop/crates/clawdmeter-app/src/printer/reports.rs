//! The printer's reports over MQTT: its state in full once, then whatever
//! changes. The only message ever sent asks it to repeat that state.

use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use clawdmeter_core::printer::certificate_name;
use clawdmeter_core::printer::mqtt::{self, Packet};
use clawdmeter_core::unix_now;

use super::{lock, pause, tls, Endpoint, Problem, SharedState};

const PING_EVERY: Duration = Duration::from_secs(25);
/// Nothing at all for this long, not even a ping's answer: it's gone.
const SILENCE: Duration = Duration::from_secs(70);
/// Waits between attempts (s).
const RETRY: [u64; 4] = [3, 5, 10, 30];
/// The wait after a refused code: it stays wrong until someone changes it.
const RETRY_CODE: u64 = 60;

/// Follow the printer until `stop`.
pub fn follow(e: &Endpoint, shared: &SharedState, stop: &AtomicBool) {
    let mut failures = 0;
    while !stop.load(Ordering::Relaxed) {
        let started = Instant::now();
        let Err(problem) = session(e, shared, stop) else { return };
        let mut s = lock(shared);
        s.connected = false;
        if s.problem != Some(problem) {
            log::info!("printer: {}", problem.text());
        }
        s.problem = Some(problem);
        drop(s);
        failures = if started.elapsed() > Duration::from_secs(60) { 0 } else { failures + 1 };
        let wait = RETRY[failures.min(RETRY.len() - 1)];
        pause(stop, if problem == Problem::Code { RETRY_CODE } else { wait });
    }
}

/// One connection. `Ok` only when told to stop.
fn session(e: &Endpoint, shared: &SharedState, stop: &AtomicBool) -> Result<(), Problem> {
    let (mut s, certificate) = tls::open(e, e.mqtt_port)?;
    // The printer's topics carry its serial number, its certificate's name.
    let serial = certificate_name(&certificate).ok_or(Problem::Closed)?;
    // A client of its own per run, or two computers would push each other off.
    let client = format!("clawdmeter-{:08x}", std::process::id() ^ unix_now() as u32);
    tls::write(&mut s, &mqtt::connect(&client, "bblp", &e.config.code, 60))?;
    let mut buf = Vec::new();
    let (mut heard, mut pinged) = (Instant::now(), Instant::now());
    while !stop.load(Ordering::Relaxed) {
        if tls::read(&mut s, &mut buf)? {
            heard = Instant::now();
        } else if heard.elapsed() > SILENCE {
            return Err(Problem::Broken);
        }
        if pinged.elapsed() > PING_EVERY {
            pinged = Instant::now();
            tls::write(&mut s, &mqtt::ping())?;
        }
        while let Some(p) = mqtt::take(&mut buf).map_err(|_| Problem::Broken)? {
            match p {
                Packet::Connected(0) => {
                    log::info!("printer connected");
                    tls::write(&mut s, &mqtt::subscribe(&format!("device/{serial}/report")))?;
                    let ask = br#"{"pushing":{"sequence_id":"0","command":"pushall"}}"#;
                    tls::write(&mut s, &mqtt::publish(&format!("device/{serial}/request"), ask))?;
                }
                Packet::Connected(4 | 5) => return Err(Problem::Code),
                Packet::Connected(_) => return Err(Problem::Broken),
                Packet::Message(m) => {
                    let Ok(report) = serde_json::from_slice(&m) else { continue };
                    let mut s = lock(shared);
                    let now = unix_now();
                    if s.print.merge(&report, now) && s.print.stage.is_some() {
                        s.heard_at = now;
                        s.connected = true;
                        s.problem = None;
                    }
                }
                Packet::Other => {}
            }
        }
    }
    Ok(())
}
