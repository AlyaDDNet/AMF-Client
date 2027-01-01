# AMF 2.1.1 regression baseline

## Fixed baseline and package provenance

- Stable source baseline: `eef9be9096ccea622951d28d7ad2dff9856ca6d7` (`v2.1.1`). The captured worktree was clean and had no untracked files.
- Windows x64 Release Portable package: source `5139a944e71123357f85120d2c28b8563313075d`.
- Linux x86_64 Release Portable and Android Universal Release APK: source `eef9be9096ccea622951d28d7ad2dff9856ca6d7`.
- Package file hashes and sizes are in `D:\AMF-Backups\AMF-Client-2.1.1-Regression-Baseline-eef9be90-20261231\package-provenance.json`.

The package source revisions are intentionally per-platform. The Windows archive predates the final Linux/Android source commit, so it must not be labeled as an eef9 build.

## Existing baseline coverage

At source capture before adding the trace test, `src/test` contained 82 `*_test.cpp` files with 1,643 GoogleTest case macros. The added trace file raises the tracked count to 83 test files and 1,644 macros. The executed Windows baseline listed 1,631 GoogleTest cases, with 1,624 passing, 4 skipped, 3 pre-disabled, and no failures. Existing tests exercise product helpers and runtime subsystems, including game-world ticks, real Practice Move Tiles character behavior, input policies, persistence, configuration migration, HUD geometry, metadata formatting, updater archive/launch rules, and media lifecycle. The existing CMake `run_tests_verbose` target executes the C++ suite and the Move Tiles character runner. The existing GitHub Actions build also runs headless client/server integration tests and a Linux Valgrind/Memcheck integration job. Other existing workflows cover sanitizers, updater UI/E2E, Linux runtime packaging, Android packaging and parity checks.

The case count is an inventory count, not a coverage percentage. No stable line/branch coverage report was captured for all platforms, so no percentage is claimed. The test map and known gaps are in `coverage-matrix.md`.

## Regression gate

1. Keep the source baseline pinned. Do not rebuild or replace its reviewed golden data after a mismatch.
2. Run the full unit suite for baseline and candidate using separate build directories and the same platform/compiler/configuration. Keep the same test filter, working directory, map fixtures, and environment. Use only isolated test data directories.
3. Compare the test case inventory, pass/skip status, and the stable policy vector with `scripts/regression/compare_gtest_runs.py`. A missing baseline test, failure, changed trace, timeout, or absent trace fails the gate. Candidate-only tests are listed and still must pass.
4. Run `scripts/regression/check_build_revision.py` against the CMake-generated source. It checks that the built-in lowercase 32-character Git revision matches the exact checkout HEAD. Dynamic revision values are verified against the candidate commit rather than compared to the old baseline value.
5. Run `scripts/regression/check_behavior_golden.py` against the reviewed vector in `scripts/regression/golden/`. The golden file must first be captured by executing the stable eef9be90 build. Do not author values from source inspection. The metadata section in that trace is a deterministic serialization fixture for production formatting/packing, not a claim about a live session or the fixture values being actual build metadata.
6. Run `scripts/regression/mutation_probe.py`. It compiles actual production policy headers in temporary overlays, verifies the unmodified assertions, introduces six controlled mutations across Fast Input, aspect ratio, Impact, Music Player geometry, Presence, and AMF identity, and requires each mutant to fail. Temporary overlays are removed by the script.
7. Run existing integration and platform workflows. For protocol metadata, include packet-level tests and an EGO/manual server check when a real EGO endpoint is available. For audio, renderer, Android device, and desktop integration, record manual checks separately.
8. Review every changed file and every candidate-only behavior change. A changed policy trace is a failure until explained and explicitly approved. Never accept it by regenerating the golden automatically.

Example differential invocation after both runners have been built from the regression-baseline commit and the candidate commit:

```powershell
python scripts/regression/compare_gtest_runs.py `
  --baseline D:\builds\baseline\testrunner.exe `
  --candidate D:\builds\candidate\testrunner.exe `
  --baseline-cwd D:\builds\baseline `
  --candidate-cwd D:\builds\candidate `
  --filter '*' `
  --report D:\AMF-Backups\candidate-differential-report.json
```

The comparator checks executed test names and pass/skip outcomes plus a small production-helper trace. It does not replace end-to-end replay, visual inspection, protocol capture, or performance testing. The test assertions remain the primary behavior checks for the cases listed in the matrix.

## Performance baseline status

No trustworthy FPS, frame-time percentile, CPU/GPU, RAM/VRAM, map-load, tick-processing, prediction, or UI-latency baseline was recorded in this preparation pass. The developer workstation does not provide a reproducible fixed GPU/display/server profile, and I did not take over the user’s desktop or game session. `ImpactHistoryIndex.OptionalLargeHistoryFixtureProfile` is an existing optional history-size test, not a whole-client performance benchmark. Before an upstream integration, use a dedicated repeatable CI or lab host, publish its hardware/driver/configuration and raw runs, and compare medians and tail percentiles under the same workload. Do not turn these unmeasured items into release-gate PASS claims.

## Platform/manual checklist

- Windows: portable package integrity, Defender scan result, Discord SDK availability, Updater V2 transaction, and launch on a clean user-data directory. Record manual Defender and EGO results with the exact package SHA.
- Linux: run the packaged launcher from an extracted writable directory, then verify runtime libraries, MPRIS access, media state, lyrics, updater, and startup from a file manager context. Never test by extracting to a read-only shared mount.
- Android: verify universal APK package ID, versionCode, production certificate, install-over update without data removal, launch, server connection, touch/input, music controls, and updater behavior on emulator/device. Real-device checks must name the exact APK SHA.
- Visual/audio checks: capture comparable screenshots or videos only in isolated test profiles. Automated geometry and policy traces do not prove visual smoothness or MPRIS behavior.

## Known limits

The committed trace at `scripts/regression/golden/policy-trace-eef9be90.json` was captured from the executed Windows Release testrunner built from the stable source baseline plus test-only harness changes. It covers stable, deterministic production policy helpers for Fast Input lifecycle, Custom Aspect Ratio cursor mode, Music Player geometry, Impact checkpoint policy, Presence publication leases, AMF metadata-builder ordering/formatting, and a `CLIENTVER` packet round-trip. The packet test uses explicit sentinel values and does not claim to inspect a live connection. The generated Git revision is checked against the exact checkout HEAD separately. The full Windows GoogleTest JSON output is stored in the D: backup. The suite does not yet encode full multi-tick networked gameplay snapshots, complete prediction/render trajectories, a comprehensive HUD image corpus, live Spotify/MPRIS session recordings, or real EGO packet captures. Those are explicit coverage gaps, not implicit passes. The six mutation probes detect regressions only in the selected policy-header checks. They do not yet mutation-test config migrations, complete prediction traces, serialized network send order/UUID changes, or every Main/Dummy lifecycle path.
