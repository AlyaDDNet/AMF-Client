#!/usr/bin/env bash
set -euo pipefail
mkdir -p artifacts/android-runtime/screenshots
adb wait-for-device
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
adb logcat -d --pid="$app_pid" > artifacts/android-runtime/android-logcat.txt
adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/android-logcat.txt; then cat artifacts/android-runtime/android-logcat.txt; exit 1; fi
if grep -Eiq '(FATAL EXCEPTION|Fatal signal|SIGSEGV|ANR in org\.amfclient\.nova)' artifacts/android-runtime/emulator-logcat.txt; then cat artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
grep -F 'org.amfclient.nova' artifacts/android-runtime/activity-state.txt
