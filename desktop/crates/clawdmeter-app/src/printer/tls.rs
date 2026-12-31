//! The TLS the printer speaks. Its certificate is its own, signed by nobody
//! a computer knows, so it isn't checked: as in the maker's own app, the
//! address typed by the user is what says which machine this is.

use std::io::{self, ErrorKind};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::sync::Arc;
use std::time::Duration;

use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use rustls::{ClientConfig, ClientConnection, DigitallySignedStruct, SignatureScheme, StreamOwned};

use super::{Endpoint, Problem};

/// An encrypted connection. A read waits at most [`READ_WAIT`].
pub type Stream = StreamOwned<ClientConnection, TcpStream>;

const CONNECT_WAIT: Duration = Duration::from_secs(5);
/// How long one read waits, so a thread notices it should stop.
const READ_WAIT: Duration = Duration::from_millis(500);

#[derive(Debug)]
struct AnyCertificate(Vec<SignatureScheme>);

impl ServerCertVerifier for AnyCertificate {
    fn verify_server_cert(
        &self,
        _: &CertificateDer<'_>,
        _: &[CertificateDer<'_>],
        _: &ServerName<'_>,
        _: &[u8],
        _: UnixTime,
    ) -> Result<ServerCertVerified, rustls::Error> {
        Ok(ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        _: &[u8],
        _: &CertificateDer<'_>,
        _: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        Ok(HandshakeSignatureValid::assertion())
    }

    fn verify_tls13_signature(
        &self,
        _: &[u8],
        _: &CertificateDer<'_>,
        _: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        Ok(HandshakeSignatureValid::assertion())
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.0.clone()
    }
}

/// Connect to one of the printer's ports; the stream and the certificate it
/// showed.
pub fn open(e: &Endpoint, port: u16) -> Result<(Stream, Vec<u8>), Problem> {
    let ip = IpAddr::V4(e.config.ip);
    let mut sock =
        TcpStream::connect_timeout(&SocketAddr::new(ip, port), CONNECT_WAIT).map_err(|e| match e.kind() {
            ErrorKind::ConnectionRefused => Problem::Closed,
            _ => Problem::Unreachable,
        })?;
    let broken = |e: &dyn std::fmt::Display| {
        log::info!("printer port {port}: {e}");
        Problem::Broken
    };
    let set = |s: &TcpStream, read| {
        s.set_nodelay(true)?;
        s.set_write_timeout(Some(CONNECT_WAIT))?;
        s.set_read_timeout(Some(read))
    };
    set(&sock, CONNECT_WAIT).map_err(|e| broken(&e))?;
    let provider = rustls::crypto::ring::default_provider();
    let schemes = provider.signature_verification_algorithms.supported_schemes();
    let config = ClientConfig::builder_with_provider(Arc::new(provider))
        .with_safe_default_protocol_versions()
        .map_err(|e| broken(&e))?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(AnyCertificate(schemes)))
        .with_no_client_auth();
    let mut tls = ClientConnection::new(Arc::new(config), ServerName::from(ip)).map_err(|e| broken(&e))?;
    while tls.is_handshaking() {
        tls.complete_io(&mut sock).map_err(|e| broken(&e))?;
    }
    set(&sock, READ_WAIT).map_err(|e| broken(&e))?;
    let certificate = tls.peer_certificates().and_then(|c| c.first()).map(|c| c.to_vec()).unwrap_or_default();
    Ok((StreamOwned::new(tls, sock), certificate))
}

/// Read what there is into `buf`. `Ok(false)`: nothing came in time.
pub fn read(s: &mut Stream, buf: &mut Vec<u8>) -> Result<bool, Problem> {
    let mut piece = [0u8; 16384];
    match io::Read::read(s, &mut piece) {
        Ok(0) => Err(Problem::Broken),
        Ok(n) => {
            buf.extend(&piece[..n]);
            Ok(true)
        }
        Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted) => Ok(false),
        Err(_) => Err(Problem::Broken),
    }
}

/// Write all of it now.
pub fn write(s: &mut Stream, data: &[u8]) -> Result<(), Problem> {
    io::Write::write_all(s, data).and_then(|()| io::Write::flush(s)).map_err(|_| Problem::Broken)
}
