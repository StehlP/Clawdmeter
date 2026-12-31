//! The MQTT 3.1.1 packets a printer's reports need: connect, subscribe,
//! publish at QoS 0 and ping.

/// Largest packet taken. A full report is tens of kilobytes.
const PACKET_MAX: usize = 1 << 20;

fn text(s: &str) -> Vec<u8> {
    let mut v = (s.len() as u16).to_be_bytes().to_vec();
    v.extend(s.bytes());
    v
}

fn packet(kind: u8, body: &[u8]) -> Vec<u8> {
    let mut v = vec![kind];
    let mut n = body.len();
    loop {
        let more = n > 127;
        v.push((n % 128) as u8 | if more { 0x80 } else { 0 });
        n /= 128;
        if !more {
            break;
        }
    }
    v.extend(body);
    v
}

/// CONNECT with a user name and password, a clean session and this keepalive.
pub fn connect(client: &str, user: &str, password: &str, keepalive_secs: u16) -> Vec<u8> {
    let mut b = text("MQTT");
    b.extend([4, 0xc2]);
    b.extend(keepalive_secs.to_be_bytes());
    for s in [client, user, password] {
        b.extend(text(s));
    }
    packet(0x10, &b)
}

/// SUBSCRIBE to one topic at QoS 0.
pub fn subscribe(topic: &str) -> Vec<u8> {
    let mut b = vec![0, 1];
    b.extend(text(topic));
    b.push(0);
    packet(0x82, &b)
}

/// PUBLISH at QoS 0.
pub fn publish(topic: &str, message: &[u8]) -> Vec<u8> {
    let mut b = text(topic);
    b.extend(message);
    packet(0x30, &b)
}

/// PINGREQ.
pub fn ping() -> Vec<u8> {
    packet(0xc0, &[])
}

/// A packet from the printer.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Packet {
    /// CONNACK and its return code (0: accepted; 4 and 5: a wrong code).
    Connected(u8),
    /// PUBLISH: the message.
    Message(Vec<u8>),
    /// Anything else.
    Other,
}

/// Take the first whole packet off `buf`; `Ok(None)` when it needs more
/// bytes, `Err` when it isn't MQTT.
pub fn take(buf: &mut Vec<u8>) -> Result<Option<Packet>, &'static str> {
    let (mut len, mut at) = (0usize, 1);
    loop {
        let Some(&b) = buf.get(at) else { return Ok(None) };
        len |= usize::from(b & 0x7f) << (7 * (at - 1));
        at += 1;
        if b & 0x80 == 0 {
            break;
        }
        if at > 4 {
            return Err("a packet length that isn't MQTT");
        }
    }
    if len > PACKET_MAX {
        return Err("a packet too large to be a report");
    }
    if buf.len() < at + len {
        return Ok(None);
    }
    let kind = buf[0];
    let body: Vec<u8> = buf.drain(..at + len).skip(at).collect();
    Ok(Some(match kind >> 4 {
        2 => Packet::Connected(*body.get(1).ok_or("a short CONNACK")?),
        3 => {
            let topic = body.get(..2).ok_or("a short PUBLISH")?;
            let start = 2 + usize::from(u16::from_be_bytes([topic[0], topic[1]])) + if kind & 6 != 0 { 2 } else { 0 };
            Packet::Message(body.get(start..).ok_or("a short PUBLISH")?.to_vec())
        }
        _ => Packet::Other,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn packets_come_whole_out_of_a_stream() {
        let long = vec![b'x'; 20_000];
        let mut stream = vec![0x20, 2, 0, 0];
        stream.extend(publish("device/1/report", &long));
        stream.extend([0xd0, 0]);
        let (mut buf, mut got) = (Vec::new(), Vec::new());
        for piece in stream.chunks(1500) {
            buf.extend(piece);
            while let Some(p) = take(&mut buf).unwrap() {
                got.push(p);
            }
        }
        assert_eq!(got, [Packet::Connected(0), Packet::Message(long), Packet::Other]);
        assert!(buf.is_empty());
    }

    #[test]
    fn a_message_with_an_id_and_bad_bytes() {
        let mut b = vec![0x32, 6, 0, 1, b't', 0, 9, b'm'];
        assert_eq!(take(&mut b), Ok(Some(Packet::Message(b"m".to_vec()))));
        assert!(take(&mut vec![0x30, 0xff, 0xff, 0xff, 0xff, 1]).is_err());
        assert!(take(&mut vec![0x30, 0xff, 0xff, 0xff, 0x7f]).is_err());
        assert!(take(&mut vec![0x30, 2, 0, 9]).is_err());
    }

    #[test]
    fn connect_carries_the_sign_in() {
        let c = connect("clawdmeter", "bblp", "CODE", 60);
        assert_eq!(c[0], 0x10);
        assert_eq!(usize::from(c[1]), c.len() - 2);
        assert_eq!(&c[2..12], &[0, 4, b'M', b'Q', b'T', b'T', 4, 0xc2, 0, 60]);
        assert!(c.ends_with(b"\x00\x04bblp\x00\x04CODE"));
    }
}
