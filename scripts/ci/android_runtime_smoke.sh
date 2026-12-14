#!/usr/bin/env bash
set -euo pipefail
mkdir -p artifacts/android-runtime/screenshots
adb wait-for-device
cp artifacts/upgrade-test/ANDROID-UPGRADE-TEST.txt artifacts/android-runtime/
adb install artifacts/apk/AMFClient-2.1.0-Nova-Android.apk
activity='org.amfclient.nova/org.amfclient.nova.ClientActivity'
printf 'Resolved launcher activity: %s\n' "$activity" > artifacts/android-runtime/activity-launch.txt
adb shell am start -W -n "$activity" >> artifacts/android-runtime/activity-launch.txt
cat artifacts/android-runtime/activity-launch.txt
grep -F 'Status: ok' artifacts/android-runtime/activity-launch.txt
sleep 2
adb shell screencap -p /sdcard/amf-fullscreen-consent.png
adb pull /sdcard/amf-fullscreen-consent.png artifacts/android-runtime/screenshots/fullscreen-consent.png
display_size=$(adb shell wm size | sed -n 's/.*: \([0-9][0-9]*\)x\([0-9][0-9]*\).*/\1 \2/p' | tail -n 1)
read -r display_width display_height <<< "$display_size"
if [ -z "${display_width:-}" ] || [ -z "${display_height:-}" ]; then
	echo "Could not determine emulator display size: $display_size" >&2
	exit 1
fi
# Android 15 shows an immersive-mode confirmation on first launch. Dismiss its
# centered "Got it" button instead of tapping an unrelated point in the game.
consent_x=$((display_width * 76 / 100))
consent_y=$((display_height * 46 / 100))
printf 'Dismissed Android fullscreen confirmation at %sx%s on %sx%s display.\n' "$consent_x" "$consent_y" "$display_width" "$display_height" >> artifacts/android-runtime/activity-launch.txt
adb shell input tap "$consent_x" "$consent_y"
sleep 2
adb shell screencap -p /sdcard/amf-after-fullscreen-consent.png
adb pull /sdcard/amf-after-fullscreen-consent.png artifacts/android-runtime/screenshots/after-fullscreen-consent.png
# Give first-run asset initialization time to finish on software-rendered CI
# emulators before treating a screenshot as the home screen.
sleep 50
app_pid=$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r' || true)
if [ -z "$app_pid" ]; then adb shell ps -A | grep -F org.amfclient.nova || true; adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
adb shell dumpsys activity activities > artifacts/android-runtime/activity-state.txt
adb shell wm size > artifacts/android-runtime/display.txt
adb shell wm density >> artifacts/android-runtime/display.txt
adb logcat -d --pid="$app_pid" > artifacts/android-runtime/startup-logcat.txt
adb shell screencap -p /sdcard/amf-home.png
adb pull /sdcard/amf-home.png artifacts/android-runtime/screenshots/00-home.png
touch_x=$((display_width * 97 / 100))
touch_y=$((display_height * 96 / 100))
printf 'Sent a synthetic touch tap at %sx%s after startup.\n' "$touch_x" "$touch_y" >> artifacts/android-runtime/activity-launch.txt
adb shell input tap "$touch_x" "$touch_y"
adb shell screencap -p /sdcard/amf-after-touch.png
adb pull /sdcard/amf-after-touch.png artifacts/android-runtime/screenshots/01-after-touch.png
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
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/startup-logcat.txt; then cat artifacts/android-runtime/startup-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/android-logcat.txt; then cat artifacts/android-runtime/android-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/emulator-logcat.txt; then cat artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
grep -F 'org.amfclient.nova' artifacts/android-runtime/activity-state.txt
