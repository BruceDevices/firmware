#ifndef __RSSI_TRACKER_H__
#define __RSSI_TRACKER_H__

#include <Arduino.h>
#include <IPAddress.h>

void rssiTrackBle(const String &name, const String &address);

#if !defined(LITE_VERSION)
void rssiTrackWifi(const String &name, const String &mac, const IPAddress &ip);
#endif

#endif
