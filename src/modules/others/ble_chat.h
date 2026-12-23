#ifndef __BLE_CHAT_H__
#define __BLE_CHAT_H__

// BLE advertisement chat between bruise devices.
// Messages are carried as advertisement names: "bruise-chat:<text>".
// One device advertises while the other scans; both run this app.
void ble_chat_app();

#endif
