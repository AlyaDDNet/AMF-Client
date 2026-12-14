#!/usr/bin/env python3
"""Give an isolated updater E2E build a higher client version."""
from pathlib import Path

path = Path("src/game/version.h")
text = path.read_text(encoding="utf-8")
old = '#define AMF_CLIENT_VERSION "2.1.0"'
new = '#define AMF_CLIENT_VERSION "2.1.1"'
old_display = '#define AMF_CLIENT_VERSION_DISPLAY "2.1 \\u2014 Nova Edition"'
new_display = '#define AMF_CLIENT_VERSION_DISPLAY "2.1.1 \\u2014 Updater E2E"'
if text.count(old) != 1 or text.count(old_display) != 1:
	raise SystemExit("Expected AMF 2.1.0 version declarations were not found exactly once")
path.write_text(text.replace(old, new).replace(old_display, new_display), encoding="utf-8")
print("Prepared disposable 2.1.1 updater E2E build; DDNet protocol version was left unchanged.")
