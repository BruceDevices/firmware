---
name: bruce-app-emericklaw-bruce-device-info-app-device-inf-a95679af
description: Use when controlling this exact Bruce App Store variant.
---
# Device Info

Identity: `emericklaw/Bruce-Device-Info-App/Device Info`

Dedicated tool: `bruce_app_emericklaw_bruce_device_info_app_device_inf_a95679af`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `read_device_info`, `read_battery`, `read_storage`, `read_memory`, `read_screen`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.
