//! The printer's camera: RTSP over TLS, H.264 decoded here, each picture the
//! sender asks for cropped and scaled to the board's size and cut into JPEG
//! strips. Pictures stay in memory; none is saved.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Mutex;
use std::time::{Duration, Instant};

use clawdmeter_core::printer::rtsp::{self, Auth, Depacketizer, Item};
use clawdmeter_core::printer::{CameraAsk, Picture, Strip, STRIP_BYTES_MAX, STRIP_ROWS};
use jpeg_encoder::{ColorType, Encoder, SamplingFactor};
use openh264::decoder::Decoder;
use openh264::formats::YUVSource;

use super::{lock, pause, tls, Endpoint, Problem, SharedState};

const ANSWER_WAIT: Duration = Duration::from_secs(8);
const KEEP_ALIVE: Duration = Duration::from_secs(25);
/// No picture for this long: start over.
const NO_PICTURE: Duration = Duration::from_secs(12);
/// How often the log says how it goes.
const PACE_EVERY: Duration = Duration::from_secs(30);
/// JPEG qualities to try, until a strip fits the board's buffer.
const QUALITIES: [u8; 4] = [62, 45, 30, 15];

/// A strip that didn't change is sent again this often, in case the board
/// missed it.
const STRIP_EVERY: Duration = Duration::from_secs(4);
/// Mean difference of a 16x16 block, out of 255, that counts as a change:
/// above what the video's compression makes of a still view.
const CHANGE: u32 = 5;

/// Pictures held for the sender: the printer sends its few a second in bursts.
const HELD: usize = 2;

/// Hands pictures from the camera's thread to the sender, in order. Only one
/// there is room for is scaled and compressed.
#[derive(Debug, Default)]
pub struct View {
    wanted: AtomicBool,
    start_over: AtomicBool,
    pictures: Mutex<VecDeque<Picture>>,
}

impl View {
    /// Ask for the next pictures, as many as there is room for.
    pub fn want(&self) {
        if self.pictures.lock().is_ok_and(|p| p.len() < HELD) {
            self.wanted.store(true, Ordering::Release);
        }
    }

    /// The next one, once it's there.
    pub fn take(&self) -> Option<Picture> {
        self.pictures.lock().ok()?.pop_front()
    }

    /// The board missed something: the next picture has every strip.
    pub fn start_over(&self) {
        self.start_over.store(true, Ordering::Release);
        if let Ok(mut p) = self.pictures.lock() {
            p.clear();
        }
    }

    fn put(&self, picture: Picture) {
        if let Ok(mut p) = self.pictures.lock() {
            p.push_back(picture);
            self.wanted.store(p.len() < HELD, Ordering::Release);
        }
    }
}

/// How the camera's side goes, for the log.
struct Pace {
    since: Instant,
    decoded: u32,
    decoding: Duration,
    prepared: u32,
    preparing: Duration,
}

impl Pace {
    fn new() -> Self {
        Self { since: Instant::now(), decoded: 0, decoding: Duration::ZERO, prepared: 0, preparing: Duration::ZERO }
    }
}

impl Drop for Pace {
    fn drop(&mut self) {
        let secs = self.since.elapsed().as_secs_f32();
        if self.decoded > 0 && secs > 1. {
            log::info!(
                "camera: {:.1} pictures/s decoded, {:.1} ms each; {} prepared, {:.1} ms each",
                self.decoded as f32 / secs,
                self.decoding.as_secs_f32() * 1000. / self.decoded as f32,
                self.prepared,
                self.preparing.as_secs_f32() * 1000. / self.prepared.max(1) as f32,
            );
        }
    }
}

/// What the board has been sent of each strip, and when.
#[derive(Default)]
struct Sent(Vec<Option<(Vec<u8>, Instant)>>);

impl Sent {
    /// The strips of a picture that differ from what the board has, or are due
    /// again; `None` when there are none.
    fn changes(&mut self, rgb: &[u8], width: usize, now: Instant) -> Option<Picture> {
        let parts: Vec<&[u8]> = rgb.chunks(width * 3 * STRIP_ROWS).collect();
        self.0.resize(parts.len(), None);
        let mut changed = Vec::new();
        for (i, (part, had)) in parts.iter().zip(&mut self.0).enumerate() {
            let same = had
                .as_ref()
                .is_some_and(|(old, at)| now.duration_since(*at) < STRIP_EVERY && !differs(old, part, width));
            if !same {
                changed.push(Strip { index: i as u8, jpeg: jpeg(part, width)? });
                *had = Some((part.to_vec(), now));
            }
        }
        (!changed.is_empty()).then_some(Picture { strips: parts.len() as u8, changed })
    }
}

/// Some 16x16 block of the two is not the same.
fn differs(a: &[u8], b: &[u8], width: usize) -> bool {
    if a.len() != b.len() {
        return true;
    }
    let (row, block) = (width * 3, 16 * 3);
    a.chunks(row * 16).zip(b.chunks(row * 16)).any(|(a, b)| {
        (0..row).step_by(block).any(|x| {
            let end = (x + block).min(row);
            let (mut sum, mut n) = (0u32, 0u32);
            for (a, b) in a.chunks_exact(row).zip(b.chunks_exact(row)) {
                sum += a[x..end].iter().zip(&b[x..end]).map(|(a, b)| u32::from(a.abs_diff(*b))).sum::<u32>();
                n += (end - x) as u32;
            }
            sum >= CHANGE * n.max(1)
        })
    })
}

/// Read the camera into `view` until `stop`.
pub fn run(e: &Endpoint, ask: CameraAsk, shared: &SharedState, view: &View, stop: &AtomicBool) {
    while !stop.load(Ordering::Relaxed) {
        let Err(problem) = session(e, ask, shared, view, stop) else { return };
        if stop.load(Ordering::Relaxed) {
            return;
        }
        log::info!("camera: {}", problem.camera_text());
        lock(shared).camera_problem = Some(problem);
        pause(stop, if problem == Problem::Code { 30 } else { 3 });
    }
}

/// The requests of one connection.
struct Session<'a> {
    stream: tls::Stream,
    buf: Vec<u8>,
    code: &'a str,
    auth: Option<Auth>,
    id: Option<String>,
    seq: u32,
}

impl Session<'_> {
    fn send(&mut self, method: &str, url: &str, extra: &str) -> Result<(), Problem> {
        self.seq += 1;
        let mut r = format!("{method} {url} RTSP/1.0\r\nCSeq: {}\r\nUser-Agent: Clawdmeter\r\n", self.seq);
        if let Some(a) = &self.auth {
            r += &format!("Authorization: {}\r\n", a.header("bblp", self.code, method, url, self.seq));
        }
        if let Some(id) = &self.id {
            r += &format!("Session: {id}\r\n");
        }
        tls::write(&mut self.stream, format!("{r}{extra}\r\n").as_bytes())
    }

    /// Send a request and wait for its answer, signing in when asked to.
    fn ask(&mut self, method: &str, url: &str, extra: &str, stop: &AtomicBool) -> Result<rtsp::Answer, Problem> {
        for attempt in 0..2 {
            self.send(method, url, extra)?;
            let answer = self.answer(stop)?;
            match answer.status {
                200 => return Ok(answer),
                401 if attempt == 0 => self.auth = Some(Auth::from_answer(&answer).ok_or(Problem::Code)?),
                401 | 403 => return Err(Problem::Code),
                status => {
                    log::info!("camera: {method} answered {status}");
                    return Err(if status == 404 { Problem::Closed } else { Problem::Broken });
                }
            }
        }
        Err(Problem::Code)
    }

    fn answer(&mut self, stop: &AtomicBool) -> Result<rtsp::Answer, Problem> {
        let since = Instant::now();
        while since.elapsed() < ANSWER_WAIT && !stop.load(Ordering::Relaxed) {
            while let Some(item) = rtsp::take(&mut self.buf).map_err(|_| Problem::Broken)? {
                if let Item::Answer(a) = item {
                    return Ok(a);
                }
            }
            tls::read(&mut self.stream, &mut self.buf)?;
        }
        Err(Problem::Broken)
    }
}

/// One connection. `Ok` only when told to stop.
fn session(e: &Endpoint, ask: CameraAsk, shared: &SharedState, view: &View, stop: &AtomicBool) -> Result<(), Problem> {
    let (stream, _) = tls::open(e, e.camera_port)?;
    let mut s = Session { stream, buf: Vec::new(), code: &e.config.code, auth: None, id: None, seq: 0 };
    let url = format!("rtsps://{}:{}/streaming/live/1", e.config.ip, e.camera_port);
    let can = s.ask("OPTIONS", &url, "", stop)?;
    let keep_alive =
        if can.header("Public").is_some_and(|p| p.contains("GET_PARAMETER")) { "GET_PARAMETER" } else { "OPTIONS" };
    let sdp = s.ask("DESCRIBE", &url, "Accept: application/sdp\r\n", stop)?;
    let base = sdp.header("Content-Base").unwrap_or(&url).to_owned();
    let video = rtsp::video(&sdp.body, &base).ok_or(Problem::Closed)?;
    let setup = s.ask("SETUP", &video.control, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n", stop)?;
    let id = setup.header("Session").ok_or(Problem::Broken)?;
    s.id = Some(id.split(';').next().unwrap_or(id).trim().to_owned());
    s.ask("PLAY", &base, "Range: npt=0.000-\r\n", stop)?;

    let mut decoder = Decoder::new().map_err(|e| {
        log::warn!("no video decoder: {e}");
        Problem::Broken
    })?;
    if !video.headers.is_empty() {
        let _ = decoder.decode(&video.headers);
    }
    let mut units = Depacketizer::default();
    let (mut seen, mut kept) = (Instant::now(), Instant::now());
    let mut first = true;
    let mut sent = Sent::default();
    view.start_over();
    let mut pace = Pace::new();
    while !stop.load(Ordering::Relaxed) {
        while let Some(item) = rtsp::take(&mut s.buf).map_err(|_| Problem::Broken)? {
            let Item::Rtp(packet) = item else { continue };
            let Some(unit) = units.push(&packet) else { continue };
            // An error is a picture that needs one that was missed; the next
            // key picture puts it right.
            let from = Instant::now();
            let picture = decoder.decode(&unit);
            pace.decoding += from.elapsed();
            let Ok(Some(picture)) = picture else { continue };
            pace.decoded += 1;
            seen = Instant::now();
            if std::mem::take(&mut first) {
                log::info!("camera: {}x{}", picture.dimensions().0, picture.dimensions().1);
                lock(shared).camera_problem = None;
            }
            if view.wanted.load(Ordering::Acquire) {
                if view.start_over.swap(false, Ordering::AcqRel) {
                    sent = Sent::default();
                }
                let from = Instant::now();
                // With nothing changed, the next picture is tried.
                let rgb = Yuv::of(&picture).map(|p| scale(&p, ask.width, ask.height));
                if let Some(p) = rgb.and_then(|rgb| sent.changes(&rgb, ask.width, Instant::now())) {
                    view.put(p);
                }
                pace.prepared += 1;
                pace.preparing += from.elapsed();
            }
        }
        if pace.since.elapsed() > PACE_EVERY {
            pace = Pace::new();
        }
        tls::read(&mut s.stream, &mut s.buf)?;
        if seen.elapsed() > NO_PICTURE {
            return Err(Problem::Broken);
        }
        if kept.elapsed() > KEEP_ALIVE {
            kept = Instant::now();
            s.send(keep_alive, &base, "")?;
        }
    }
    let _ = s.send("TEARDOWN", &base, "");
    Ok(())
}

/// A decoded picture: full-size brightness, half-size colour.
struct Yuv<'a> {
    width: usize,
    height: usize,
    planes: [&'a [u8]; 3],
    strides: [usize; 3],
}

impl<'a> Yuv<'a> {
    fn of(p: &'a impl YUVSource) -> Option<Self> {
        let (width, height) = p.dimensions();
        let (a, b, c) = p.strides();
        let (planes, strides) = ([p.y(), p.u(), p.v()], [a, b, c]);
        let whole = |i: usize, w: usize, h: usize| strides[i] >= w && planes[i].len() >= strides[i] * (h - 1) + w;
        let ok =
            width >= 2 && height >= 2 && whole(0, width, height) && (1..3).all(|i| whole(i, width / 2, height / 2));
        ok.then_some(Yuv { width, height, planes, strides })
    }

    /// The mean of a plane over a box.
    fn mean(&self, plane: usize, x: (usize, usize), y: (usize, usize)) -> i32 {
        let mut sum = 0u32;
        for row in y.0..y.1 {
            let at = row * self.strides[plane];
            sum += self.planes[plane][at + x.0..at + x.1].iter().map(|b| u32::from(*b)).sum::<u32>();
        }
        (sum / ((x.1 - x.0) * (y.1 - y.0)) as u32) as i32
    }
}

/// The middle of the picture filling `w` x `h`, as RGB.
fn scale(p: &Yuv, w: usize, h: usize) -> Vec<u8> {
    // The part with the board's proportions.
    let (cw, ch) = if p.width * h > w * p.height { (p.height * w / h, p.height) } else { (p.width, p.width * h / w) };
    let (left, top) = ((p.width - cw) / 2, (p.height - ch) / 2);
    let spans = |n: usize, from: usize, size: usize, all: usize| -> Vec<(usize, usize)> {
        (0..n)
            .map(|i| {
                let a = (from + i * size / n).min(all - 1);
                (a, (from + (i + 1) * size / n).clamp(a + 1, all))
            })
            .collect()
    };
    let half = |s: &(usize, usize), all: usize| {
        let a = (s.0 / 2).min(all - 1);
        (a, s.1.div_ceil(2).clamp(a + 1, all))
    };
    let (xs, ys) = (spans(w, left, cw, p.width), spans(h, top, ch, p.height));
    let mut rgb = Vec::with_capacity(w * h * 3);
    for y in &ys {
        let cy = half(y, p.height / 2);
        for x in &xs {
            let cx = half(x, p.width / 2);
            // BT.709, limited range, in 1/1024ths.
            let l = (p.mean(0, *x, *y) - 16) * 1192;
            let (u, v) = (p.mean(1, cx, cy) - 128, p.mean(2, cx, cy) - 128);
            let px = [l + 1836 * v, l - 218 * u - 546 * v, l + 2163 * u];
            rgb.extend(px.map(|c| ((c + 512) >> 10).clamp(0, 255) as u8));
        }
    }
    rgb
}

/// A strip as a JPEG the board can hold.
fn jpeg(rgb: &[u8], width: usize) -> Option<Vec<u8>> {
    QUALITIES.iter().find_map(|&q| {
        let mut jpeg = Vec::new();
        let mut enc = Encoder::new(&mut jpeg, q);
        enc.set_sampling_factor(SamplingFactor::F_2_2);
        // The standard tables: with ones made for the strip the encoder writes
        // a scan per colour, which the board's decoder (TJpgDec) refuses.
        enc.set_optimized_huffman_tables(false);
        enc.encode(rgb, width as u16, (rgb.len() / width / 3) as u16, ColorType::Rgb).ok()?;
        (jpeg.len() <= STRIP_BYTES_MAX).then_some(jpeg)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Left half red, right half blue, as BT.709 has them.
    fn halves(width: usize, height: usize) -> [Vec<u8>; 3] {
        let plane = |w: usize, h: usize, a: u8, b: u8| -> Vec<u8> {
            (0..w * h).map(|i| if i % w < w / 2 { a } else { b }).collect()
        };
        [plane(width, height, 63, 32), plane(width / 2, height / 2, 102, 240), plane(width / 2, height / 2, 240, 118)]
    }

    #[test]
    fn fills_the_board_and_keeps_the_colours() {
        let [y, u, v] = halves(1920, 1080);
        let p = Yuv { width: 1920, height: 1080, planes: [&y, &u, &v], strides: [1920, 960, 960] };
        for (w, h) in [(480, 352), (368, 272), (320, 128), (134, 96), (450, 336)] {
            let rgb = scale(&p, w, h);
            assert_eq!(rgb.len(), w * h * 3);
            let near = |x: usize, want: [u8; 3]| {
                let at = (h / 2 * w + x) * 3;
                let got = &rgb[at..at + 3];
                assert!(got.iter().zip(want).all(|(a, b)| a.abs_diff(b) < 6), "{w}x{h} at {x}: {got:?}");
            };
            near(2, [255, 0, 0]);
            near(w - 3, [0, 0, 255]);
            let p = Sent::default().changes(&rgb, w, Instant::now()).unwrap();
            assert_eq!((usize::from(p.strips), p.changed.len()), (h.div_ceil(STRIP_ROWS), h.div_ceil(STRIP_ROWS)));
        }
    }

    #[test]
    fn a_picture_smaller_than_the_board_still_fills_it() {
        let [y, u, v] = halves(64, 48);
        let p = Yuv { width: 64, height: 48, planes: [&y, &u, &v], strides: [64, 32, 32] };
        assert_eq!(scale(&p, 480, 352).len(), 480 * 352 * 3);
    }

    #[test]
    fn the_noisiest_strip_still_fits() {
        let mut n = 1u32;
        let noise: Vec<u8> = (0..1024 * 100 * 3)
            .map(|_| {
                n = n.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                (n >> 24) as u8
            })
            .collect();
        let made = jpeg(&noise[..480 * STRIP_ROWS * 3], 480).expect("a strip that fits");
        assert!(made.len() <= STRIP_BYTES_MAX && made.starts_with(&[0xff, 0xd8]));
    }

    #[test]
    fn a_strip_is_one_scan_of_all_colours() {
        let made = jpeg(&vec![90; 480 * STRIP_ROWS * 3], 480).unwrap();
        let mut at = 2;
        while made[at + 1] != 0xda {
            assert_ne!(made[at + 1], 0xc2, "not progressive");
            at += 2 + usize::from(u16::from_be_bytes([made[at + 2], made[at + 3]]));
        }
        assert_eq!(made[at + 4], 3, "what TJpgDec reads");
    }

    #[test]
    fn only_what_moved_is_sent() {
        let (w, h, t) = (480, 352, Instant::now());
        let mut rgb = vec![90u8; w * h * 3];
        let mut sent = Sent::default();
        let indexes = |p: Option<Picture>| -> Vec<u8> {
            p.map(|p| p.changed.iter().map(|s| s.index).collect()).unwrap_or_default()
        };
        assert_eq!(indexes(sent.changes(&rgb, w, t)), [0, 1, 2, 3, 4, 5, 6, 7]);
        for (i, b) in rgb.iter_mut().enumerate() {
            *b += (i % 3) as u8; // compression noise
        }
        assert_eq!(indexes(sent.changes(&rgb, w, t)), [0u8; 0]);
        for y in 100..112 {
            rgb[(y * w + 470) * 3..(y * w + 480) * 3].fill(200); // something small, at the edge
        }
        assert_eq!(indexes(sent.changes(&rgb, w, t)), [2]);
        assert_eq!(indexes(sent.changes(&rgb, w, t)), [0u8; 0]);
        assert_eq!(indexes(sent.changes(&rgb, w, t + STRIP_EVERY)).len(), 8, "each again now and then");
    }

    #[test]
    fn a_picture_is_made_only_when_asked_for() {
        let v = View::default();
        assert!(!v.wanted.load(Ordering::Relaxed));
        v.want();
        let p = Picture { strips: 1, changed: vec![Strip { index: 0, jpeg: vec![1] }] };
        v.put(p.clone());
        assert!(v.wanted.load(Ordering::Relaxed), "room for the second of a burst");
        v.put(Picture { strips: 2, ..p.clone() });
        v.want();
        assert!(!v.wanted.load(Ordering::Relaxed), "two are waiting already");
        assert_eq!(v.take(), Some(p.clone()), "in order");
        assert_eq!(v.take().map(|p| p.strips), Some(2));
        assert_eq!(v.take(), None);
        v.put(p);
        v.start_over();
        assert_eq!(v.take(), None, "it may build on what the board missed");
    }
}
