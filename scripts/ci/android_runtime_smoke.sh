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
sleep 20
app_pid=$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r' || true)
if [ -z "$app_pid" ]; then adb shell ps -A | grep -F org.amfclient.nova || true; adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
adb shell dumpsys activity activities > artifacts/android-runtime/activity-state.txt
adb shell wm size > artifacts/android-runtime/display.txt
adb shell wm density >> artifacts/android-runtime/display.txt
adb shell screencap -p /sdcard/amf-home.png
adb pull /sdcard/amf-home.png artifacts/android-runtime/screenshots/00-home.png
adb shell input tap 540 960
adb shell screencap -p /sdcard/amf-after-touch.png
adb pull /sdcard/amf-after-touch.png artifacts/android-runtime/screenshots/01-after-touch.png
sleep 1
test -n "$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r')"
user_files="/sdcard/Android/data/org.amfclient.nova/files/user"
# The Google APIs CI image is a userdebug emulator, but Android's scoped
# storage correctly prevents the adb shell UID from writing Android/data.
# Use root only on this disposable emulator so the test can seed an
# app-specific external-storage file; the packaged APK and its permissions
# remain unchanged.
root_output=$(adb root)
printf '%s\n' "$root_output"
case "$root_output" in
  *"restarting adbd as root"*|*"adbd is already running as root"*) ;;
  *) echo 'The CI emulator does not permit root adb for the isolated data-preservation fixture.' >&2; exit 1 ;;
esac
adb wait-for-device
test "$(adb shell id -u | tr -d '\r')" = "0"
adb shell "mkdir -p '$user_files' && printf 'android update preservation sentinel\\n' > '$user_files/amf-update-preservation-sentinel.txt'"
printf 'Installing a higher-version APK signed with the same release certificate.\n' >> artifacts/android-runtime/activity-launch.txt
adb install -r artifacts/upgrade-test/AMFClient-Android-Upgrade-Test.apk | tee artifacts/android-runtime/apk-update-install.txt
test "$(adb shell "cat '$user_files/amf-update-preservation-sentinel.txt'" | tr -d '\r')" = "android update preservation sentinel"
echo 'App-specific external user data survived same-certificate APK update.' > artifacts/android-runtime/apk-update-data-preservation.txt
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
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/android-logcat.txt; then cat artifacts/android-runtime/android-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/emulator-logcat.txt; then cat artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
grep -F 'org.amfclient.nova' artifacts/android-runtime/activity-state.txt
