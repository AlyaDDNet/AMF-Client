#!/usr/bin/env python3
"""Create a short-lived CI-only trusted CA/HTTPS certificate for URL interception."""
import argparse
from datetime import datetime, timedelta, timezone
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--cert", required=True, type=Path)
	parser.add_argument("--key", required=True, type=Path)
	args = parser.parse_args()
	key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
	name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "AMF Updater Ephemeral CI E2E")])
	now = datetime.now(timezone.utc)
	certificate = (
		x509.CertificateBuilder()
		.subject_name(name)
		.issuer_name(name)
		.public_key(key.public_key())
		.serial_number(x509.random_serial_number())
		.not_valid_before(now - timedelta(minutes=2))
		.not_valid_after(now + timedelta(days=1))
		.add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
		.add_extension(x509.KeyUsage(digital_signature=True, key_encipherment=True, key_cert_sign=True,
			crl_sign=True, content_commitment=False, data_encipherment=False, key_agreement=False,
			encipher_only=False, decipher_only=False), critical=True)
		.add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
		.add_extension(x509.SubjectAlternativeName([
			x509.DNSName("api.github.com"),
			x509.DNSName("github.com"),
			x509.DNSName("amf-client-presence.amfclient.workers.dev"),
		]), critical=False)
		.sign(key, hashes.SHA256())
	)
	args.cert.parent.mkdir(parents=True, exist_ok=True)
	args.key.parent.mkdir(parents=True, exist_ok=True)
	args.key.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
	args.cert.write_bytes(certificate.public_bytes(serialization.Encoding.PEM))
	args.key.chmod(0o600)
	print("Created ephemeral CI-only CA and SAN certificate for api.github.com/github.com; private key stays in runner temp storage.")


if __name__ == "__main__":
	main()
