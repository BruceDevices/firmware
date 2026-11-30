---
name: bruce-app-emericklaw-bruce-lock-device-app-lock-devic-3703c2c0
description: Use when controlling this exact Bruce App Store variant.
---
# Lock Device

Identity: `emericklaw/Bruce-Lock-Device-App/Lock Device`

Dedicated tool: `bruce_app_emericklaw_bruce_lock_device_app_lock_devic_3703c2c0`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `read_lock_policy`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `set_lock_policy`. Never claim these are available.
