---
name: bruce-app-brucedevices-firmware-crypto-prices-1ab31b1f
description: Use when controlling this exact Bruce App Store variant.
---
# Crypto Prices

Identity: `BruceDevices/firmware/Crypto Prices`

Dedicated tool: `bruce_app_brucedevices_firmware_crypto_prices_1ab31b1f`.

Read `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.

Available action names: `describe`, `inspect_installation`, `job_status`.

Arguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.

Native implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.

Require explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.

Blocked/unimplemented features: `fetch_prices`. Never claim these are available.
