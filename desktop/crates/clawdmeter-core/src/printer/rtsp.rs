//! The printer camera's stream: RTSP answers, Basic and Digest sign-in, the
//! video's description, and H.264 put back together from RTP packets that
//! share the RTSP connection.

use base64::engine::general_purpose::STANDARD as BASE64;
use base64::Engine as _;
use md5::{Digest as _, Md5};

/// Largest answer or access unit taken.
const SIZE_MAX: usize = 4 << 20;

/// Something the camera sent.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Item {
    /// The answer to a request.
    Answer(Answer),
    /// An RTP packet of the video (channel 0).
    Rtp(Vec<u8>),
    /// A packet of another channel.
    Other,
}

/// An RTSP answer.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Answer {
    /// Status code.
    pub status: u16,
    headers: Vec<(String, String)>,
    /// Its body (the SDP).
    pub body: String,
}

impl Answer {
    /// Every value of a header (a server may offer several sign-ins).
    pub fn headers<'a>(&'a self, name: &'a str) -> impl Iterator<Item = &'a str> {
        self.headers.iter().filter(move |(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_str())
    }

    /// The first value of a header.
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_str())
    }
}

/// Take the first whole item off `buf`; `Ok(None)` when it needs more bytes.
pub fn take(buf: &mut Vec<u8>) -> Result<Option<Item>, &'static str> {
    if buf.first() == Some(&b'$') {
        if buf.len() < 4 {
            return Ok(None);
        }
        let len = usize::from(u16::from_be_bytes([buf[2], buf[3]]));
        if buf.len() < 4 + len {
            return Ok(None);
        }
        let channel = buf[1];
        let data = buf.drain(..4 + len).skip(4).collect();
        return Ok(Some(if channel == 0 { Item::Rtp(data) } else { Item::Other }));
    }
    let Some(end) = buf.windows(4).position(|w| w == b"\r\n\r\n") else {
        return if buf.len() > 65_536 { Err("an answer that isn't RTSP") } else { Ok(None) };
    };
    let head = String::from_utf8_lossy(&buf[..end]).into_owned();
    let mut lines = head.split("\r\n");
    let first = lines.next().unwrap_or_default();
    let status = first.strip_prefix("RTSP/1.0 ").and_then(|r| r.get(..3)?.parse().ok());
    let headers: Vec<(String, String)> =
        lines.filter_map(|l| l.split_once(':')).map(|(k, v)| (k.trim().to_owned(), v.trim().to_owned())).collect();
    let mut answer = Answer { status: status.ok_or("an answer that isn't RTSP")?, headers, body: String::new() };
    let len: usize = answer.header("Content-Length").and_then(|v| v.parse().ok()).unwrap_or(0);
    if len > SIZE_MAX {
        return Err("an answer too large");
    }
    if buf.len() < end + 4 + len {
        return Ok(None);
    }
    let body: Vec<u8> = buf.drain(..end + 4 + len).skip(end + 4).collect();
    answer.body = String::from_utf8_lossy(&body).into_owned();
    Ok(Some(Item::Answer(answer)))
}

/// How the camera wants the sign-in, from its 401 answer.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Auth {
    /// User and password as they are (inside TLS).
    Basic,
    /// A hash of them.
    Digest {
        /// What the server calls itself.
        realm: String,
        /// Its number for this sign-in.
        nonce: String,
        /// It wants the `auth` quality of protection.
        qop: bool,
    },
}

fn md5_hex(s: &str) -> String {
    Md5::digest(s.as_bytes()).iter().map(|b| format!("{b:02x}")).collect()
}

/// `key="value"` in a sign-in header.
fn param(header: &str, key: &str) -> Option<String> {
    let key = format!("{key}=");
    let (at, _) = header.match_indices(&key).find(|(i, _)| header[..*i].ends_with([' ', ',']))?;
    let value = &header[at + key.len()..];
    Some(match value.strip_prefix('"') {
        Some(v) => v.split('"').next().unwrap_or_default().to_owned(),
        None => value.split(',').next().unwrap_or_default().trim().to_owned(),
    })
}

impl Auth {
    /// The best of what a 401 offers: Digest over Basic.
    pub fn from_answer(a: &Answer) -> Option<Self> {
        let offers: Vec<&str> = a.headers("WWW-Authenticate").collect();
        let digest = offers.iter().find(|h| h.starts_with("Digest")).and_then(|h| {
            Some(Auth::Digest { realm: param(h, "realm")?, nonce: param(h, "nonce")?, qop: h.contains("qop=") })
        });
        digest.or_else(|| offers.iter().any(|h| h.starts_with("Basic")).then_some(Auth::Basic))
    }

    /// The `Authorization` value for one request. `count` numbers the
    /// requests of a sign-in.
    pub fn header(&self, user: &str, password: &str, method: &str, url: &str, count: u32) -> String {
        match self {
            Auth::Basic => format!("Basic {}", BASE64.encode(format!("{user}:{password}"))),
            Auth::Digest { realm, nonce, qop } => {
                let ha1 = md5_hex(&format!("{user}:{realm}:{password}"));
                let ha2 = md5_hex(&format!("{method}:{url}"));
                let base = format!("Digest username=\"{user}\", realm=\"{realm}\", nonce=\"{nonce}\", uri=\"{url}\"");
                if *qop {
                    let cnonce = md5_hex(&format!("{nonce}{count}"));
                    let r = md5_hex(&format!("{ha1}:{nonce}:{count:08x}:{cnonce}:auth:{ha2}"));
                    format!("{base}, response=\"{r}\", qop=auth, nc={count:08x}, cnonce=\"{cnonce}\"")
                } else {
                    format!("{base}, response=\"{}\"", md5_hex(&format!("{ha1}:{nonce}:{ha2}")))
                }
            }
        }
    }
}

/// The video in an SDP.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Video {
    /// Its address, for SETUP.
    pub control: String,
    /// The stream's parameter sets, ready for the decoder (Annex B).
    pub headers: Vec<u8>,
}

/// Find the H.264 video in an SDP. `base` is what its addresses are relative
/// to.
pub fn video(sdp: &str, base: &str) -> Option<Video> {
    let mut lines = sdp.lines().map(str::trim).skip_while(|l| !l.starts_with("m=video"));
    lines.next()?;
    let (mut control, mut headers, mut h264) = (None, Vec::new(), false);
    for l in lines.take_while(|l| !l.starts_with("m=")) {
        if let Some(c) = l.strip_prefix("a=control:") {
            control = Some(c.to_owned());
        }
        h264 |= l.starts_with("a=rtpmap:") && l.contains("H264/");
        if let Some((_, sets)) = l.split_once("sprop-parameter-sets=") {
            for set in sets.split(';').next().unwrap_or_default().split(',') {
                if let Ok(nal) = BASE64.decode(set.trim()) {
                    headers.extend([0, 0, 0, 1]);
                    headers.extend(nal);
                }
            }
        }
    }
    let control = match control {
        Some(c) if c.contains("://") => c,
        Some(c) if c != "*" => format!("{}/{c}", base.trim_end_matches('/')),
        _ => base.to_owned(),
    };
    h264.then_some(Video { control, headers })
}

/// Puts access units (one picture each) back together from RTP packets.
#[derive(Debug, Default)]
pub struct Depacketizer {
    unit: Vec<u8>,
    /// A fragmented NAL is being put together.
    fragment: bool,
    next: Option<u16>,
    /// A packet of this picture is missing.
    broken: bool,
}

impl Depacketizer {
    fn nal(&mut self, nal: &[u8]) {
        self.unit.extend([0, 0, 0, 1]);
        self.unit.extend(nal);
    }

    /// Take a packet; the picture it completes, in Annex B.
    pub fn push(&mut self, rtp: &[u8]) -> Option<Vec<u8>> {
        if rtp.len() < 12 || rtp[0] >> 6 != 2 {
            return None;
        }
        let seq = u16::from_be_bytes([rtp[2], rtp[3]]);
        if self.next.is_some_and(|n| n != seq) {
            self.broken = true;
        }
        self.next = Some(seq.wrapping_add(1));
        let marker = rtp[1] & 0x80 != 0;
        let mut start = 12 + 4 * usize::from(rtp[0] & 0x0f);
        if rtp[0] & 0x10 != 0 {
            let words = rtp.get(start + 2..start + 4)?;
            start += 4 + 4 * usize::from(u16::from_be_bytes([words[0], words[1]]));
        }
        let padding = if rtp[0] & 0x20 != 0 { usize::from(*rtp.last()?) } else { 0 };
        let data = rtp.get(start..rtp.len().checked_sub(padding)?)?;
        match data.first().map(|b| b & 0x1f) {
            Some(1..=23) => self.nal(data),
            Some(24) => {
                let mut rest = &data[1..];
                while rest.len() > 2 {
                    let n = usize::from(u16::from_be_bytes([rest[0], rest[1]]));
                    let Some(nal) = rest.get(2..2 + n) else { break };
                    self.nal(nal);
                    rest = &rest[2 + n..];
                }
            }
            Some(28) if data.len() > 2 => {
                if data[1] & 0x80 != 0 {
                    self.fragment = true;
                    self.nal(&[data[0] & 0xe0 | data[1] & 0x1f]);
                }
                if self.fragment {
                    self.unit.extend(&data[2..]);
                }
                if data[1] & 0x40 != 0 {
                    self.fragment = false;
                }
            }
            _ => {}
        }
        if self.unit.len() > SIZE_MAX {
            self.unit.clear();
            self.broken = true;
        }
        if !marker {
            return None;
        }
        self.fragment = false;
        let unit = std::mem::take(&mut self.unit);
        (!std::mem::take(&mut self.broken) && !unit.is_empty()).then_some(unit)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn answers_and_packets_share_the_stream() {
        let stream = b"RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Length: 4\r\n\r\nv=0\n$\x00\x00\x03abc$\x01\x00\x01zRTSP/1.0 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"x\"\r\nWWW-Authenticate: Digest realm=\"LIVE555 Streaming Media\", nonce=\"ab12\"\r\n\r\n";
        let (mut buf, mut got) = (Vec::new(), Vec::new());
        for b in stream {
            buf.push(*b);
            while let Some(i) = take(&mut buf).unwrap() {
                got.push(i);
            }
        }
        assert_eq!(got.len(), 4);
        assert!(matches!(&got[0], Item::Answer(a) if a.status == 200 && a.body == "v=0\n"));
        assert_eq!(got[1], Item::Rtp(b"abc".to_vec()));
        assert_eq!(got[2], Item::Other);
        let Item::Answer(a) = &got[3] else { panic!() };
        let auth = Auth::from_answer(a).unwrap();
        let digest = Auth::Digest { realm: "LIVE555 Streaming Media".into(), nonce: "ab12".into(), qop: false };
        assert_eq!(auth, digest);
        assert!(take(&mut b"HTTP/1.1 200 OK\r\n\r\n".to_vec()).is_err());
    }

    /// RFC 2617's own example.
    #[test]
    fn digest_answers() {
        let auth = Auth::Digest {
            realm: "testrealm@host.com".into(),
            nonce: "dcd98b7102dd2f0e8b11d0f600bfb0c093".into(),
            qop: false,
        };
        let h = auth.header("Mufasa", "Circle Of Life", "GET", "/dir/index.html", 1);
        assert!(h.contains("response=\"670fd8c2df070c60b045671b8b24ff02\""), "{h}");
        assert!(!h.contains("Circle"));
        assert_eq!(Auth::Basic.header("bblp", "CODE", "PLAY", "x", 1), "Basic YmJscDpDT0RF");
    }

    #[test]
    fn finds_the_video() {
        let sdp = "v=0\r\na=control:*\r\nm=audio 0 RTP/AVP 97\r\na=control:track2\r\nm=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1;sprop-parameter-sets=Z0I=,aM4=;x=1\r\na=control:track1\r\n";
        let v = video(sdp, "rtsp://10.0.0.2/live/1/").unwrap();
        assert_eq!(v.control, "rtsp://10.0.0.2/live/1/track1");
        assert_eq!(v.headers, [0, 0, 0, 1, 0x67, 0x42, 0, 0, 0, 1, 0x68, 0xce]);
        assert_eq!(video("v=0\r\nm=audio 0 RTP/AVP 97\r\n", "x"), None);
    }

    fn rtp(seq: u16, marker: bool, data: &[u8]) -> Vec<u8> {
        let mut v = vec![0x80, 96 | if marker { 0x80 } else { 0 }];
        v.extend(seq.to_be_bytes());
        v.extend([0; 8]);
        v.extend(data);
        v
    }

    #[test]
    fn pictures_come_back_together() {
        let mut d = Depacketizer::default();
        assert_eq!(d.push(&rtp(65534, false, &[24, 0, 2, 0x67, 1, 0, 1, 0x68])), None);
        assert_eq!(d.push(&rtp(65535, false, &[0x7c, 0x85, 1, 2])), None);
        let unit = d.push(&rtp(0, true, &[0x7c, 0x45, 3])).unwrap();
        assert_eq!(unit, [0, 0, 0, 1, 0x67, 1, 0, 0, 0, 1, 0x68, 0, 0, 0, 1, 0x65, 1, 2, 3]);
        // One missing packet costs its picture, not the next.
        assert_eq!(d.push(&rtp(1, false, &[0x7c, 0x81, 1])), None);
        assert_eq!(d.push(&rtp(3, true, &[0x7c, 0x41, 1])), None);
        assert_eq!(d.push(&rtp(4, true, &[0x41, 9])).unwrap(), [0, 0, 0, 1, 0x41, 9]);
        assert_eq!(d.push(&[0x80, 0]), None);
    }
}
