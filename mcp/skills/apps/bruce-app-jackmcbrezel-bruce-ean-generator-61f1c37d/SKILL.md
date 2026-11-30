---
name: bruce-app-jackmcbrezel-bruce-ean-generator-61f1c37d
description: Use when controlling this exact Bruce App Store variant.
---
# EAN13

Identity: `jackmcbrezel/bruce-ean-generator`

Dedicated tool: `bruce_app_jackmcbrezel_bruce_ean_generator_61f1c37d`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `build_ean13`, `list_saved_codes`, `save_code`, `delete_code`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.
