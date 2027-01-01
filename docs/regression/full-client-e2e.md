# Full-client local-server regression scenario

## What the CI scenario executes

`.github/workflows/amf-full-client-regression.yml` builds two real Linux GUI clients and two real DDNet servers. One pair is built from the pinned stable source `eef9be9096ccea622951d28d7ad2dff9856ca6d7`. The other pair is built from the workflow candidate commit. The same test harness, Xvfb display size, test map, compiler options, and scripted sequence are used for both.

The test client runs under Xvfb with software OpenGL. It receives real X11 keyboard and pointer events through SDL. FIFO console input only establishes binds, chooses the test input mode and manages the connection lifecycle. The test sets `amf_input_mode 1` and confirms the value through the client's console output. It then holds direction, jump, hook, fire and weapon-switch keys while moving the pointer, first on Main and then on Dummy. It disconnects Dummy, reconnects Main, and shuts the server down cleanly so TeeHistorian can finish its file.

The running server provides two independent observations:

- TeeHistorian records joins, accepted player inputs, input releases, the server's position trace and the CLIENTVER data accepted by the local server.
- A separate observer compiled only when `AMF_REGRESSION_TRACE` is defined records the actual received message bytes, UUID, system/vital flags, connection ID and order. The stable baseline checkout receives the same observer through `apply_wire_observer.py`. The observer runs after message-ID unpack and before normal packet handling. It does not rewrite or consume packets. Neither the macro nor the observer is enabled in product/release builds.

The test checks the generated 32-character revision against the server-observed CLIENTVER string, parses the wire payloads, verifies AMF metadata UUID ordering and vital flags before NETMSG_INFO, checks Build Date/Time against compile-time literals embedded in the exact executable, checks reported EXE Size against that executable, validates Main/Dummy/reconnect coverage, checks real Input packet fields and release events, and verifies the server position changed in the commanded direction. The comparator normalizes only values that must differ between builds, such as source revision, build clock, connection UUID, tick numbers and executable size. It compares the stable behavioral contracts and rejects missing evidence.

## Integration mutation probes

After the stable and candidate live traces compare successfully, CI creates three temporary source mutations in its disposable candidate checkout and rebuilds the actual client:

- Skip a real Hook press in `CControls::ConKeyInputState`.
- Skip the AMF identity UUID message in `CClient::SendAmfClientInfo`.
- Drop actual `NETMSG_INPUT` sends in `CClient::SendMsg`.

Each mutant is run through the same real X11 → SDL → binds/controls → input build → network → server scenario. Each must fail for its intended missing server-observed event. CI restores each file from the exact checkout and rebuilds the pristine candidate before applying the next mutation. These checks validate three integration paths. They do not demonstrate comprehensive mutation resistance for every AMF subsystem.

The Python mutation tests for the evidence comparator validate malformed traces and omitted contracts. They are contract-checker tests, not substitutes for the three source-level live-client mutation probes.

## Current limits and release blockers

This first deterministic session is intentionally narrow. It does not yet capture the client's internal prediction world, fast-predicted versus regular-predicted positions, correction events, per-frame render positions, or a complete snapshot sequence. TeeHistorian proves server-applied input and authoritative positions, not every internal client state.

It does not cover every AMF input mode, Salatik/Saiko/Saiko+/Debounce combinations, weapon/fire/hook boundary combinations, Freeze/Unfreeze, Ninja, rescue, teleport, death/respawn, map changes, runtime setting changes, simulated ping/jitter/loss, long sessions, or real Impact scoring. The single test mode is Fast Input with live Main and Dummy key events. These omissions require additional deterministic scenarios before claiming those contracts are end-to-end protected.

The workflow executes a rendered OpenGL client under Xvfb so input routing and actual startup are real. It does not capture or compare visual frames. HUD, Music Player, cat, keyboard indicator, aspect ratio, cursor, menu and renderer image behavior remain unverified by this workflow. Vulkan is disabled in this specific test build and has no frame parity evidence. Real MPRIS/Spotify and audio output are also outside this environment.

No real EGO connection is made. Local packet reception verifies actual client serialization and what a compatible local DDNet server accepted. It cannot prove the production EGO server's authorization or interpretation. EGO compatibility remains an owner/admin-controlled manual check against an exact build SHA.

The GitHub workflow's successful status must be made a required check in repository branch protection before it can function as an enforced merge gate. The development branch was found unprotected during this audit. If repository permissions or policy prevent that configuration, this workflow is evidence-producing but not an enforced gate.

Until these missing state, visual, performance and external-service scenarios are tested or recorded as required manual sign-offs, the regression preparation is incomplete and future release approval remains blocked.
