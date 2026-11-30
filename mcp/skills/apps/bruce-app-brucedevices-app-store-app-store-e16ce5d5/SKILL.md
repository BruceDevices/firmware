---
name: bruce-app-brucedevices-app-store-app-store-e16ce5d5
description: Use when controlling this exact Bruce App Store variant.
---
# App Store

Identity: `BruceDevices/App-Store/App Store`

Dedicated tool: `bruce_app_brucedevices_app_store_app_store_e16ce5d5`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `list_categories`, `list_category`, `app_status`, `install_app`, `delete_app`. Never claim these are available.
