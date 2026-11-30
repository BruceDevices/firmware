# App Store MCP integration — draft engineering status

**Not release-ready. Do not flash the oversized integrated image.**

## Implemented work

- Pinned catalog inventory: 71 entries (25 functional apps, 13 games, 33 theme variants), with slug-derived IDs separating duplicate display names.
- 71 dedicated tool definitions and 71 matching agent skill packages in `mcp/skills/apps/`.
- 52 reviewed functional action records: 25 implemented adapters and 27 explicitly blocked actions. Missing MiskaJuro Morse Code source remains separately unavailable; no encoder behavior was invented for it.
- Native MicroQuickJS evaluator, typed argument checks, paginated tool discovery, main/UI-task dispatch and interpreter ownership/stop hooks.
- Installed-file identity checks, source-reviewed supported UI keys and asynchronous launch/key/stop result semantics. These are not headless game-score APIs.
- Theme compatibility, pinned file digests, PNG/GIF signatures/header dimensions, color/LED range checks, apply readback, session-local snapshots and guarded exact memory revert.
- Serial shim handles boot logs and asynchronous notifications without confusing them with a correlated response. JSON output escapes device text correctly.
- Offline source reviews and asset hashes. 628 of 629 pinned catalog files were hashed; one upstream app file returns 404. Mad Shark's pinned theme JSON is malformed and references a missing asset.

## Validation actually executed

- 219 Node VM contract tests passed with explicit API-boundary fakes. These are not hardware tests.
- Real pinned MicroQuickJS engine exercised adapter syntax, negative arguments, calculator vectors, EAN/Morse vectors and explicit audio-boundary fakes.
- Current host test discovery: 25 tests passed. This includes source wiring contracts, real host compilation of JSON/schema helpers and the production image-header parser. Source-contract tests are not concurrency or hardware proof.
- The last integrated embedded-registry T-Deck build compiled and linked. Its merged image was 5,172,304 bytes, beyond the application boundary at 4,718,592 bytes (`custom_16Mb.csv`). PlatformIO's total-flash size check did not catch the partition overrun.
- On-device acceptance failed after that oversized flash; the device reboot-looped. A complete pre-test flash backup was restored with esptool hash verification. USB MCP ping then responded under both tested DTR settings. Saved configuration was not independently reread after restoration; full-flash restoration is the available recovery evidence.

## Current WIP boundary

The generated C++ registry still represents the last embedded-table integration. `catalog.py` now starts an integrity-pinned external-manifest redesign to avoid expanding the application partition into the user's filesystem. Its generator/build/runtime integration is **not complete**. Do not regenerate the header expecting the current C++ consumer to support the new descriptor format. A fresh full build and reproducibility check are pending for this exact draft head.

`partition_guard.py` rejects the oversized merged image. It is a standalone guard at present, not yet a mandatory PlatformIO or flashing hook. It must be integrated into the actual build/flash path before further deployment.

No firmware binary or private flash/configuration backup is included in this contribution. Generated skill archives can be recreated once the manifest redesign is coherent; package manifests describe experimental interfaces, not proven device capability.

## Release gates

- Finish the manifest redesign with firmware-pinned integrity checks; do not expose caller-supplied JavaScript or accept arbitrary manifest bodies.
- Enforce the real application partition capacity before producing or flashing a deployable artifact. Preserve the existing filesystem, startup app and saved network profiles; do not silently repartition.
- Rebuild the exact final head, regenerate all artifacts consistently and rerun host tests.
- Run USB, authenticated HTTP and BLE end-to-end checks separately, including pagination, events, failures, timeouts and ownership/concurrency behavior.
- Test compatible board/peripheral combinations after additional Bruce ESP32 hardware arrives (expected approximately one week, not a fixed delivery date).
- Test actual physical controls, audio, storage, theme apply/revert and applicable radio/HID functions with explicit authorized scope and required peripherals. Unsupported or absent hardware is not a passed test.
- Resolve or retain explicit source/dependency/licensing/hardware blockers for remaining actions. Never advertise proposal inventory or launch aliases as implemented feature coverage.
- Keep the upstream PR draft until the release gates pass. No merge/review-ready claim is made.

## Boundaries

No app assets are redistributed here; source provenance is retained. Unknown device metadata is not universal compatibility. Same-name install paths can collide. Theme validation checks pinned bytes and image headers, not full image decompression. Theme snapshots are volatile and revert is session-local, not persisted configuration restoration. Native blocking functions are not forcibly bounded by the JS interrupt deadline. Preserve all credentials and device backups outside the repository and public attachments.
