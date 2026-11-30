---
name: bruce-app-creeperrick-brucestore-cyber-hacker-v2-240x-a289cd29
description: Use when controlling this exact Bruce App Store variant.
---
# Cyber Hacker v2

Identity: `CreeperRick/BruceStore/Cyber Hacker v2 240x135`

Dedicated tool: `bruce_app_creeperrick_brucestore_cyber_hacker_v2_240x_a289cd29`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `validate_theme`, `apply_theme`, `revert_theme`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.
