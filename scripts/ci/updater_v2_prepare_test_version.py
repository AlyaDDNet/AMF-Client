#!/usr/bin/env python3
"""Give an isolated updater E2E build a higher client version."""
from pathlib import Path

path = Path("src/game/version.h")
text = path.read_text(encoding="utf-8")
old = '#define AMF_CLIENT_VERSION "2.1.1"'
new = '#define AMF_CLIENT_VERSION "2.1.2"'
old_display = '#define AMF_CLIENT_VERSION_DISPLAY "2.1.1 \\u2014 Nova Edition"'
new_display = '#define AMF_CLIENT_VERSION_DISPLAY "2.1.2 \\u2014 Updater E2E"'
old_android_code = '#define AMF_CLIENT_ANDROID_VERSION_CODE 20025'
new_android_code = '#define AMF_CLIENT_ANDROID_VERSION_CODE 20026'
if text.count(old) != 1 or text.count(old_display) != 1 or text.count(old_android_code) != 1:
	raise SystemExit("Expected AMF 2.1.1 version declarations were not found exactly once")
path.write_text(text.replace(old, new).replace(old_display, new_display).replace(old_android_code, new_android_code), encoding="utf-8")
print("Prepared disposable 2.1.2 updater E2E build; DDNet protocol version was left unchanged.")
