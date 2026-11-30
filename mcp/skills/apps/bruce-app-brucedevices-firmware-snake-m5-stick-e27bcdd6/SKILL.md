---
name: bruce-app-brucedevices-firmware-snake-m5-stick-e27bcdd6
description: Use when controlling this exact Bruce App Store variant.
---
# Snake

Identity: `BruceDevices/firmware/Snake M5 Stick`

Dedicated tool: `bruce_app_brucedevices_firmware_snake_m5_stick_e27bcdd6`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `launch_ui`, `ui_key`, `stop_ui`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.
