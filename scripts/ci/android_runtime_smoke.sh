#!/usr/bin/env bash
set -euo pipefail
mkdir -p artifacts/android-runtime/screenshots
adb wait-for-device
cp artifacts/upgrade-test/ANDROID-UPGRADE-TEST.txt artifacts/android-runtime/
adb install artifacts/apk/AMFClient-2.1.0-Nova-Android.apk
app_files='/sdcard/Android/data/org.amfclient.nova/files'
# Avoid Android 15's immersive-mode confirmation dialog in the headless
# emulator. Its confirmation window can ANR on software-rendered CI runners
# while the game rotates into landscape, before the app receives input.
adb shell settings put secure immersive_mode_confirmations confirmed
adb logcat -c
# First launch lets the application create its own Android-scoped user folders
# and unpack assets. Do not pre-create app-owned directories as the shell user.
activity='org.amfclient.nova/org.amfclient.nova.ClientActivity'
printf 'Resolved launcher activity: %s\n' "$activity" > artifacts/android-runtime/activity-launch.txt
adb shell am start -W -n "$activity" >> artifacts/android-runtime/activity-launch.txt
cat artifacts/android-runtime/activity-launch.txt
grep -F 'Status: ok' artifacts/android-runtime/activity-launch.txt
# Give first-run storage and asset initialization time to finish.
sleep 60
app_pid=$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r' || true)
if [ -z "$app_pid" ]; then adb shell ps -A | grep -F org.amfclient.nova || true; adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
adb shell "test -d '$app_files/user'"
# Keep the production APK non-debuggable and let Android scoped storage enforce
# its normal permissions. Shell UID cannot write the app-owned CFG directory.
# Move through the clean-install language/welcome/player prompts first, then
# close the AMF informational overlay with its displayed Backspace shortcut.
# Leave the persistent "Do not show on startup" preference unchanged.
printf 'Clean-install startup; use the displayed prompts, then close AMF information with Backspace.\n' > artifacts/android-runtime/startup-navigation.txt
adb shell input keyevent 4
printf 'KEYCODE_BACK: clean-install navigation step 1.\n' >> artifacts/android-runtime/startup-navigation.txt
sleep 2
adb shell input keyevent 4
printf 'KEYCODE_BACK: clean-install navigation step 2.\n' >> artifacts/android-runtime/startup-navigation.txt
sleep 2
adb shell input keyevent 66
printf 'KEYCODE_ENTER: clean-install navigation step 3.\n' >> artifacts/android-runtime/startup-navigation.txt
sleep 2
adb shell input keyevent 67
printf 'KEYCODE_DEL: close AMF information overlay; startup preference unchanged.\n' >> artifacts/android-runtime/startup-navigation.txt
sleep 3
test -n "$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r')"
adb shell dumpsys activity activities > artifacts/android-runtime/activity-state.txt
adb shell dumpsys window > artifacts/android-runtime/window-state.txt
adb shell wm size > artifacts/android-runtime/display.txt
adb shell wm density >> artifacts/android-runtime/display.txt
adb logcat -d --pid="$app_pid" > artifacts/android-runtime/startup-logcat.txt
adb shell screencap -p /sdcard/amf-home.png
adb pull /sdcard/amf-home.png artifacts/android-runtime/screenshots/00-home.png
grep -F 'mFocusedWindow=Window{' artifacts/android-runtime/window-state.txt | grep -F 'org.amfclient.nova/org.amfclient.nova.ClientActivity'
sleep 1
test -n "$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r')"
sentinel_path="/sdcard/Download/amf-update-preservation-sentinel.txt"
# Do not bypass Android's scoped-storage policy in the production-signed APK.
# The emulator shell may seed a shared Download file, which lets this smoke
# verify package replacement while explicitly not claiming a private-CFG test.
adb shell mkdir -p /sdcard/Download
printf 'android update preservation sentinel\n' | adb shell "cat > '$sentinel_path'"
printf 'Installing a higher-version APK signed with the same release certificate.\n' >> artifacts/android-runtime/activity-launch.txt
adb install -r artifacts/upgrade-test/AMFClient-Android-Upgrade-Test.apk | tee artifacts/android-runtime/apk-update-install.txt
test "$(adb shell "cat '$sentinel_path'" | tr -d '\r')" = "android update preservation sentinel"
echo 'Shared Download sentinel survived same-certificate APK update; private application data was not directly inspected.' > artifacts/android-runtime/apk-update-data-preservation.txt
adb shell am force-stop org.amfclient.nova
adb shell am start -W -n "$activity" >> artifacts/android-runtime/activity-launch.txt
grep -F 'Status: ok' artifacts/android-runtime/activity-launch.txt | tail -n 1
sleep 5
adb shell dumpsys package org.amfclient.nova | grep -m 1 'versionCode=' > artifacts/android-runtime/installed-version.txt
cat artifacts/android-runtime/installed-version.txt
grep -Eq 'versionCode=[0-9]+' artifacts/android-runtime/installed-version.txt
installed_code=$(sed -n 's/.*versionCode=\([0-9][0-9]*\).*/\1/p' artifacts/android-runtime/installed-version.txt)
expected_code=$(sed -n 's/^Update versionCode: //p' artifacts/upgrade-test/ANDROID-UPGRADE-TEST.txt)
test -n "$installed_code" && test -n "$expected_code" && test "$installed_code" = "$expected_code"
app_pid=$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r' || true)
test -n "$app_pid"
adb logcat -d --pid="$app_pid" > artifacts/android-runtime/android-logcat.txt
adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in (org\.amfclient\.nova|system))' artifacts/android-runtime/startup-logcat.txt; then cat artifacts/android-runtime/startup-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in (org\.amfclient\.nova|system))' artifacts/android-runtime/android-logcat.txt; then cat artifacts/android-runtime/android-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in (org\.amfclient\.nova|system))' artifacts/android-runtime/emulator-logcat.txt; then cat artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
grep -F 'org.amfclient.nova' artifacts/android-runtime/activity-state.txt
