#!/usr/bin/env bash
set -euo pipefail
mkdir -p artifacts/android-runtime/screenshots
adb wait-for-device
cp artifacts/upgrade-test/ANDROID-UPGRADE-TEST.txt artifacts/android-runtime/
adb install artifacts/apk/AMFClient-2.1.0-Nova-Android.apk
app_files='/sdcard/Android/data/org.amfclient.nova/files'
test_cfg="$app_files/user/settings_ddnet.cfg"
test_name="amfci${GITHUB_RUN_ID: -8}"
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
adb shell am force-stop org.amfclient.nova
# The app owns the directory; seed only a readable test config file. This
# bypasses onboarding without causing a points lookup or touching real user data.
printf 'cl_show_welcome 0\nbr_indicate_finished 0\nplayer_name %s\n' "$test_name" | adb shell "cat > '$test_cfg'"
adb shell "cat '$test_cfg'" > artifacts/android-runtime/startup-test-profile.txt
grep -Fx 'cl_show_welcome 0' artifacts/android-runtime/startup-test-profile.txt
grep -Fx 'br_indicate_finished 0' artifacts/android-runtime/startup-test-profile.txt
grep -Fx "player_name $test_name" artifacts/android-runtime/startup-test-profile.txt
adb shell am start -W -n "$activity" >> artifacts/android-runtime/activity-launch.txt
grep -F 'Status: ok' artifacts/android-runtime/activity-launch.txt | tail -n 1
# The first post-profile launch rebuilds skin caches on a cold emulator; wait
# for that asynchronous loading screen to finish before capturing the menu.
sleep 60
app_pid=$(adb shell pidof org.amfclient.nova:client_process | tr -d '\r' || true)
if [ -z "$app_pid" ]; then adb shell ps -A | grep -F org.amfclient.nova || true; adb logcat -d -v threadtime > artifacts/android-runtime/emulator-logcat.txt; exit 1; fi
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
