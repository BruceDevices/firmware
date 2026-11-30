---
name: bruce-app-mariosupr23-rgb-controller-rgb-controller-13ca4edc
description: Use when controlling this exact Bruce App Store variant.
---
# RGB Controller

Identity: `MarioSupr23/RGB-Controller/RGB Controller`

Dedicated tool: `bruce_app_mariosupr23_rgb_controller_rgb_controller_13ca4edc`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `set_rgb`, `led_off`. Never claim these are available.
