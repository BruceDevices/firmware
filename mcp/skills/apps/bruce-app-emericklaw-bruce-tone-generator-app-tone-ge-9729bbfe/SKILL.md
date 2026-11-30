---
name: bruce-app-emericklaw-bruce-tone-generator-app-tone-ge-9729bbfe
description: Use when controlling this exact Bruce App Store variant.
---
# Tone Generator

Identity: `emericklaw/Bruce-Tone-Generator-App/Tone Generator`

Dedicated tool: `bruce_app_emericklaw_bruce_tone_generator_app_tone_ge_9729bbfe`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `play_note`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.
