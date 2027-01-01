# Full-client local-server regression scenario

## What the CI scenario executes

`.github/workflows/amf-full-client-regression.yml` builds two real Linux GUI clients and two real DDNet servers. One pair is built from the pinned stable source `eef9be9096ccea622951d28d7ad2dff9856ca6d7`. The other pair is built from the workflow candidate commit. The same test harness, Xvfb display size, test map, compiler options, and scripted sequence are used for both.

The test client runs under Xvfb with software OpenGL. It receives real X11 keyboard and relative pointer events through SDL. Pointer actions use relative X11 deltas so they exercise the same movement path while SDL owns the gameplay cursor. FIFO console input only establishes binds, selects a mode and its active non-zero amount, sets Sub-Tick Aiming and manages the connection lifecycle. Before the extended matrix, CI runs one complete baseline/candidate E2E session with Fast Input active and Sub-Tick Aiming off. A mismatch stops the workflow before the 40-session matrix and mutation suite. After that smoke gate passes, CI launches a fresh isolated session for every combination of the ten supported `amf_input_mode` values and Sub-Tick Aiming OFF/ON, producing 20 baseline sessions and 20 candidate sessions. The common sequence holds direction, jump, hook, fire and weapon-switch keys while moving the pointer, first on Main and then on Dummy. Four additional mixed-key/pointer actions are generated with fixed seed `2111`, two per local tee, and their key holds and relative pointer deltas are retained in each trace for differential comparison. It disconnects both active connections through the client's normal disconnect path, waits for the client to reach OFFLINE, reconnects Main, and shuts the server down cleanly so TeeHistorian can finish its file. The seed fixes the action plan, while wall-clock delivery and server tick numbers are not deterministic.

The running server provides two independent observations:

- TeeHistorian records joins, accepted player inputs, input releases, the server's position trace and the CLIENTVER data accepted by the local server.
- A separate observer compiled only when `AMF_REGRESSION_TRACE` is defined records the actual received message bytes, UUID, system/vital flags, connection ID and order. The stable baseline checkout receives the same observer through `apply_wire_observer.py`. The observer runs after message-ID unpack and before normal packet handling. It does not rewrite or consume packets. Neither the macro nor the observer is enabled in product/release builds.
- A second observer is injected into disposable baseline/candidate source trees by `apply_prediction_observer.py`. It records mode, Sub-Tick setting, selected Main/Dummy slot, regular/final predicted ticks, mode-specific offset, regular/fast predicted coordinates and the built player input on completed predicted ticks. The inserted code is inside `#if defined(AMF_REGRESSION_TRACE)`, reads state only and is absent from ordinary builds. Both baseline and candidate receive byte-identical instrumentation before compilation.
- A third observer is injected into disposable baseline/candidate source trees by `apply_cursor_observer.py`. It records the actual relative deltas reaching `CControls::OnCursorMove` and the resulting mouse position after the production update. The trace must show horizontal movement before the server-side target-X assertion is evaluated. This separates an input-delivery failure from a later aim/input construction failure. It is compiled only under `AMF_REGRESSION_TRACE` and does not change cursor or gameplay state.
- CI caches CMake build directories only under an exact build-input key covering both checked-out source trees, all relevant source/data/build inputs, the observer injectors, fixed build configuration, and native/Rust toolchain fingerprint. The candidate commit itself is deliberately excluded so script-only commits can reuse object files. CMake's Git-ref dependencies regenerate the dynamic revision source after checkout changes, the build relinks as needed, and the E2E gate checks the generated hash against each exact checkout HEAD. An artifact is not reused from a cache-key mismatch.

The test checks the generated 32-character revision against the server-observed CLIENTVER string, parses wire payloads, verifies AMF metadata UUID ordering and vital flags before NETMSG_INFO, checks Build Date/Time against compile-time literals embedded in the exact executable, checks reported EXE Size against that executable, validates Main/Dummy/reconnect coverage, checks real Input packet fields and release events, and verifies the server position changed in the commanded direction. For every non-Off mode, a mode-specific non-zero setting is applied and the observer must report the expected local prediction offset (including Saiko+'s additional tick) and a fast-vs-regular predicted-position difference. The Off mode must report zero offset. Baseline/candidate comparison retains semantic prediction contracts, exact input-state sequences and movement direction while ignoring dynamic revision, build clock, connection identity and simulation tick values. Missing evidence fails the test. gcovr line, branch and function reports are generated separately for the product-source files actually reached by this full-client matrix. They are scoped execution evidence, not a claim of comprehensive subsystem coverage.

## Integration mutation probes

After the stable and candidate live traces compare successfully, CI creates eleven temporary source mutations in its disposable candidate checkout and rebuilds the actual client:

- Skip a real Hook press in `CControls::ConKeyInputState`.
- Skip the Hook release in `CControls::ConKeyInputState`.
- Route input-state binds for both connections into Main's state.
- Pin the actual gameplay aim target's X coordinate.
- Truncate a fractional Fast Input prediction offset instead of rounding it upward.
- Remove Saiko+'s additional local prediction tick.
- Skip the AMF identity UUID message in `CClient::SendAmfClientInfo`.
- Reverse the AMF metadata messages before `NETMSG_INFO`.
- Offset the real client-version string passed to `CLIENTVER`.
- Drop actual `NETMSG_INPUT` sends in `CClient::SendMsg`.
- Return a zero Fast Input offset from the active mode policy.

Each mutant is run through the same real X11 → SDL → binds/controls → input build/prediction → network → server scenario. Each must fail for its intended missing or changed server event or prediction contract. CI restores the mutated file from the exact checkout and rebuilds the candidate before applying the next mutation. These checks validate selected input, prediction-offset and metadata regression classes. They do not demonstrate comprehensive mutation resistance for every AMF subsystem.

The Python mutation tests for the evidence comparator validate malformed traces and omitted contracts. They are contract-checker tests, not substitutes for the eleven source-level live-client mutation probes.

## Current limits and release blockers

The live matrix exercises the end-to-end input-to-prediction-to-server path for every numeric mode with one non-zero amount per active mode, both Sub-Tick settings and one common held-key/cursor sequence. The test-only observer captures a small set of predicted and regular positions and tick offsets. It does not record every internal prediction-world entity, all per-tick snapshots, correction events, or per-frame render positions. TeeHistorian proves server-applied input and authoritative positions, not every client state transition. The matrix does not compare the full ranges of mode-specific amounts or other per-mode toggles. Input Debounce cannot be activated by this stock local server because production code gates it on EGO server identity/game type. The test intentionally does not spoof that identity. Debounce's active EGO path remains unverified here and requires a permitted EGO session or a separately authorized, non-spoofing test server fixture.

It does not cover Salatik/Saiko/Saiko+/Debounce setting combinations beyond one active prediction amount, weapon/fire/hook boundary combinations, Freeze/Unfreeze, Ninja, rescue, teleport, death/respawn, map changes, mode changes during play, simulated ping/jitter/loss, long sessions, or real Impact scoring. Those require additional deterministic fixtures before claiming those contracts are end-to-end protected.

The workflow executes a rendered OpenGL client under Xvfb so input routing and actual startup are real. It does not capture or compare visual frames. HUD, Music Player, cat, keyboard indicator, aspect ratio, cursor, menu and renderer image behavior remain unverified by this workflow. Vulkan is disabled in this specific test build and has no frame parity evidence. Real MPRIS/Spotify and audio output are also outside this environment.

No real EGO connection is made. Local packet reception verifies actual client serialization and what a compatible local DDNet server accepted. It cannot prove the production EGO server's authorization or interpretation. EGO compatibility remains an owner/admin-controlled manual check against an exact build SHA.

The GitHub workflow's successful status must be made a required check in repository branch protection before it can function as an enforced merge gate. The development branch was found unprotected during this audit. If repository permissions or policy prevent that configuration, this workflow is evidence-producing but not an enforced gate.

Until these missing state, visual, performance and external-service scenarios are tested or recorded as required manual sign-offs, the regression preparation is incomplete and future release approval remains blocked. Current CI success alone is not permission to accept an upstream update or release it.
