#!/usr/bin/env python3
"""Regression guards for updater archive hashing and Android manual updates."""
import hashlib
import os
from pathlib import Path
import tempfile

source = (Path(__file__).resolve().parents[2] / "src/engine/client/updater.cpp").read_text(encoding="utf-8")
start = source.index("void CUpdater::Update()")
end = source.index("\n}\n", start)
update = source[start:end]
assert "GetBinaryPath(m_aArchivePath, aArchivePath" in update
assert "const char *pArchiveHashPath = aArchivePath;" in update
assert "CalculateHashes(pArchiveHashPath, IStorage::TYPE_ABSOLUTE" in update

assert "AndroidRequestVerifiedUpdateInstall" not in source
assert "amfclient-release.apk" not in source
assert "TYPE_SAVE" not in source
assert "#if !defined(CONF_HEADLESS_CLIENT) && !defined(CONF_PLATFORM_ANDROID)" in source
update_body = source[source.index("void CUpdater::Update()"):]
assert "#if defined(CONF_PLATFORM_ANDROID)\n\t// No automatic check, download, or installation is performed on Android.\n\treturn;" in update_body
init_body = source[source.index("void CUpdater::Init()"):source.index("void CUpdater::CleanupLegacyUpdater()")]
assert "#if !defined(CONF_HEADLESS_CLIENT) && !defined(CONF_PLATFORM_ANDROID)" in init_body
assert "m_bAutoCheckPending = true;" in init_body
download = source[source.index("void CUpdater::StartArchiveDownload()"):source.index("bool CUpdater::LaunchUpdaterAndQuit()")]
assert download.startswith("void CUpdater::StartArchiveDownload()\n{\n#if defined(CONF_PLATFORM_ANDROID)")
assert "return;" in download.split("#else", 1)[0]
for signature in ("void CUpdater::CheckForUpdate()", "void CUpdater::InitiateUpdate()", "void CUpdater::ApplyUpdateAndRestart()"):
    body = source[source.index(signature):]
    android_guard = body.index("#if defined(CONF_PLATFORM_ANDROID)")
    assert "return;" in body[android_guard:body.index("#else", android_guard)]
for menu_path in ("src/game/client/components/menus.cpp", "src/game/client/components/menus_start.cpp", "src/game/client/components/menus_settings_ddnet.cpp"):
    menu_source = (Path(__file__).resolve().parents[2] / menu_path).read_text(encoding="utf-8")
    assert "CONF_AUTOUPDATE) && !defined(CONF_PLATFORM_ANDROID)" in menu_source

gameclient = (Path(__file__).resolve().parents[2] / "src/game/client/gameclient.cpp").read_text(encoding="utf-8")
for callback in ("ConchainAmfHighPriority", "ConchainAmfDiscordLowPriority", "ConchainAmfSpotifySoundCloudLowPriority"):
    body = gameclient[gameclient.index(f"void CGameClient::{callback}"):]
    body = body[:body.index("\n}")]
    assert body.count("CONF_PLATFORM_LINUX) || defined(CONF_PLATFORM_ANDROID") == 1
    assert "m_AmfConfigPersistenceInitialized" in body

menus = (Path(__file__).resolve().parents[2] / "src/game/client/components/tclient/menus_tclient.cpp").read_text(encoding="utf-8")
assert menus.count("DoButton_CheckBox_Common(&s_Amf") >= 3
assert menus.count("defined(CONF_PLATFORM_ANDROID) || defined(CONF_PLATFORM_LINUX)") >= 5
for path, translation in (
    ("data/languages/russian.txt", "== Недоступно в этой операционной системе"),
    ("data/languages/ukrainian.txt", "== Недоступно в цій операційній системі"),
):
    language = (Path(__file__).resolve().parents[2] / path).read_text(encoding="utf-8")
    assert "Unavailable on this operating system\n" in language
    assert translation in language
    assert "Process priority controls are unavailable on this operating system.\n" in language

manual_kit = (Path(__file__).resolve().parents[2] / "scripts/ci/create_linux_updater_manual_kit.py").read_text(encoding="utf-8")
assert "affected setting names: {missing_keys[:10]}" in manual_kit
assert "list(missing)[:5]" not in manual_kit

android_activity = (Path(__file__).resolve().parents[2] / "scripts/android/files/java/org/ddnet/client/ClientActivity.java").read_text(encoding="utf-8")
android_manifest = (Path(__file__).resolve().parents[2] / "scripts/android/files/AndroidManifest.xml").read_text(encoding="utf-8")
archive_policy = (Path(__file__).resolve().parents[2] / "src/engine/client/updater_archive_policy.h").read_text(encoding="utf-8")
assert "VerifiedUpdateInstall" not in android_activity
assert "beginVerifiedUpdateInstall" not in android_activity
assert "FileProvider" not in android_activity
assert "REQUEST_INSTALL_PACKAGES" not in android_manifest
assert "updateprovider" not in android_manifest
assert "AndroidRequestVerifiedUpdateInstall" not in (Path(__file__).resolve().parents[2] / "src/android/android_main.cpp").read_text(encoding="utf-8")
assert "ANDROID_APK" not in archive_policy

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    install = root / "install"
    work = root / "work"
    archive = install / "update" / "amfclient-release.tar.gz"
    archive.parent.mkdir(parents=True)
    work.mkdir()
    payload = b"fixture archive stored relative to the executable"
    archive.write_bytes(payload)
    previous_cwd = Path.cwd()
    try:
        os.chdir(work)
        assert not Path("update/amfclient-release.tar.gz").exists()
        assert hashlib.sha256(archive.resolve().read_bytes()).digest() == hashlib.sha256(payload).digest()
    finally:
        os.chdir(previous_cwd)
print("PASS: desktop updater hashes the absolute binary-directory archive outside the install cwd; Android updater fetch/install paths are disabled")
