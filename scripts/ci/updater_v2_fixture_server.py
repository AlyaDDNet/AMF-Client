#!/usr/bin/env python3
"""Ephemeral HTTPS GitHub-Releases fixture for updater UI E2E jobs."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import ssl
import socket
import time
from urllib.parse import urlsplit


def main() -> None:
	parser = argparse.ArgumentParser()
	parser.add_argument("--asset", required=True, type=Path)
	parser.add_argument("--name", required=True)
	parser.add_argument("--version", required=True)
	parser.add_argument("--cert", required=True, type=Path)
	parser.add_argument("--key", required=True, type=Path)
	parser.add_argument("--log", required=True, type=Path)
	parser.add_argument("--mode-file", required=True, type=Path, help="Runner-local control file; not mounted into the app")
	parser.add_argument("--port", type=int, default=443)
	parser.add_argument("--bind", default="0.0.0.0", help="Bind address; use 127.0.0.1 for a local manual fixture")
	parser.add_argument("--delay-ms", type=int, default=80)
	args = parser.parse_args()
	asset = args.asset.resolve(strict=True)
	hasher = hashlib.sha256()
	with asset.open("rb") as source:
		for chunk in iter(lambda: source.read(1024 * 1024), b""):
			hasher.update(chunk)
	digest = hasher.hexdigest()
	asset_path = f"/AlyaDDNet/AMF-Client/releases/download/{args.version}/{args.name}"
	def mode() -> str:
		try:
			value = args.mode_file.read_text(encoding="ascii").strip()
		except OSError:
			return "normal"
		return value if value in {"normal", "bad-digest", "interrupted"} else "invalid"

	class Handler(BaseHTTPRequestHandler):
		protocol_version = "HTTP/1.1"

		def log_message(self, _format: str, *values: object) -> None:
			pass

		def block_production_presence(self) -> None:
			body = b'{"error":"isolated_updater_e2e"}'
			self.close_connection = True
			self.send_response(503)
			self.send_header("Content-Type", "application/json")
			self.send_header("Cache-Control", "no-store")
			self.send_header("Connection", "close")
			self.send_header("Content-Length", str(len(body)))
			self.end_headers()
			self.wfile.write(body)
			args.log.open("a", encoding="utf-8").write("blocked-local-presence-api\n")

		def do_GET(self) -> None:
			path = urlsplit(self.path).path
			if path.startswith("/v1/"):
				self.block_production_presence()
				return
			if path == "/repos/AlyaDDNet/AMF-Client/releases":
				current_mode = mode()
				served_digest = "0" * 64 if current_mode == "bad-digest" else digest
				release = [{
					"tag_name": args.version,
					"draft": False,
					"assets": [{
						"name": args.name,
						"browser_download_url": f"https://github.com{asset_path}",
						"digest": f"sha256:{served_digest}",
					}],
				}]
				body = json.dumps(release, separators=(",", ":")).encode()
				self.send_response(200)
				self.send_header("Content-Type", "application/vnd.github+json")
				self.send_header("Cache-Control", "no-store")
				self.send_header("Content-Length", str(len(body)))
				self.end_headers()
				self.wfile.write(body)
				args.log.open("a", encoding="utf-8").write(f"release-list mode={current_mode} 200 bytes={len(body)}\n")
				return
			if path != asset_path:
				self.send_error(404)
				args.log.open("a", encoding="utf-8").write(f"not-found {path}\n")
				return
			current_mode = mode()
			body = b"controlled E2E SHA-256 mismatch" if current_mode == "bad-digest" else None
			length = len(body) if body is not None else asset.stat().st_size
			self.send_response(200)
			self.send_header("Content-Type", "application/octet-stream")
			self.send_header("Content-Length", str(length))
			self.send_header("Cache-Control", "no-store")
			self.end_headers()
			sent = 0
			try:
				if body is not None:
					self.wfile.write(body)
					self.wfile.flush()
					sent = len(body)
				elif current_mode == "interrupted":
					with asset.open("rb") as stream:
						chunk = stream.read(min(32768, max(1, length - 1)))
						self.wfile.write(chunk)
						self.wfile.flush()
						sent = len(chunk)
					self.close_connection = True
					try:
						self.connection.shutdown(socket.SHUT_RDWR)
					except OSError:
						pass
					args.log.open("a", encoding="utf-8").write(f"asset-interrupted mode={current_mode} bytes={sent}/{length}\n")
					return
				else:
					stream_context = asset.open("rb")
					with stream_context as stream:
						while chunk := stream.read(1024 * 1024):
							self.wfile.write(chunk)
							self.wfile.flush()
							sent += len(chunk)
							if args.delay_ms:
								time.sleep(args.delay_ms / 1000)
				args.log.open("a", encoding="utf-8").write(f"asset-complete mode={current_mode} 200 bytes={sent}\n")
			except (BrokenPipeError, ConnectionResetError):
				args.log.open("a", encoding="utf-8").write(f"asset-interrupted bytes={sent}/{length}\n")

		def do_POST(self) -> None:
			if urlsplit(self.path).path.startswith("/v1/"):
				self.block_production_presence()
			else:
				self.send_error(404)

	server = ThreadingHTTPServer((args.bind, args.port), Handler)
	context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
	context.minimum_version = ssl.TLSVersion.TLSv1_2
	context.load_cert_chain(str(args.cert), str(args.key))
	server.socket = context.wrap_socket(server.socket, server_side=True)
	args.log.write_text(f"fixture ready port={args.port} release={args.version} asset={args.name} size={asset.stat().st_size}\n", encoding="utf-8")
	server.serve_forever(poll_interval=0.25)


if __name__ == "__main__":
	main()
