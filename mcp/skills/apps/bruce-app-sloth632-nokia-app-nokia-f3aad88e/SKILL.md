---
name: bruce-app-sloth632-nokia-app-nokia-f3aad88e
description: Use when controlling this exact Bruce App Store variant.
---
# Nokia

Identity: `sloth632/Nokia-app/Nokia`

Dedicated tool: `bruce_app_sloth632_nokia_app_nokia_f3aad88e`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `play_ringtone`. Never claim these are available.
