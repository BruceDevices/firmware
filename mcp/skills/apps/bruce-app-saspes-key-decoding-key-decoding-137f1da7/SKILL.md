---
name: bruce-app-saspes-key-decoding-key-decoding-137f1da7
description: Use when controlling this exact Bruce App Store variant.
---
# Key Decoding

Identity: `SasPes/key-decoding/Key Decoding`

Dedicated tool: `bruce_app_saspes_key_decoding_key_decoding_137f1da7`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `list_key_profiles`, `load_key`, `save_current_key`. Never claim these are available.
