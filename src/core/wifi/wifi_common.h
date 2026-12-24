#include "core/display.h"
#include <NTPClient.h>
#include <WiFi.h>

#ifndef __WIFI_COMMON_H__
#define __WIFI_COMMON_H__
// TODO wrap in a class

// public
/**
 * @brief disconnects and turns off wifi module
 */
void wifiDisconnect();

/**
 * @brief Opens a menu to connect to a wifi
 * @param mode connection mode(AP, STA, AP_STA)
 * @note This is the primary entry point for establishing connections
 * @note returns false if wifi is already connected
 */
bool wifiConnectMenu(wifi_mode_t = WIFI_MODE_STA);

/**
 * @brief Scans the networks and tries to connect to a known network
 * @param mode connection mode(void)
 * @note This is the primary entry point for establishing connections in the Headless environment
 * @note returns true if connected successfully
 */
bool wifiConnecttoKnownNet(void);

/**
 * @brief returns MAC adress
 */
String checkMAC();

/**
 * @brief Transmits a raw 802.11 frame while respecting TX-buffer backpressure.
 *
 * esp_wifi_80211_tx() returns ESP_ERR_NO_MEM when the static TX buffers are
 * temporarily full. Callers that ignore the return value (beacon spam, deauth
 * flood, karma, pwngrid) silently drop frames when the injection loop runs faster
 * than the driver, especially under -flto with CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM
 * reduced. Here we retry briefly, yielding 1 tick for the driver to drain: injection
 * becomes self-regulated and independent of LTO and buffer count.
 *
 * @return ESP_OK if the frame was accepted; otherwise the last error.
 */
esp_err_t wifiRawTx(wifi_interface_t ifx, const void *frame, int len, uint8_t retries = 8);

/**
 * @brief Applies the configured country and 2.4 GHz channel range after esp_wifi_init().
 */
esp_err_t wifiApplyCountryConfig();

/**
 * @brief Applies the configured maximum TX power after esp_wifi_start().
 */
esp_err_t wifiApplyTxPowerConfig();

/**
 * @brief Sets an Arduino WiFi mode and reapplies persisted radio settings when enabled.
 */
bool wifiSetMode(wifi_mode_t mode);

/**
 * @brief Returns whether a 2.4 GHz channel is enabled by the configured range.
 *
 * Frequencies outside the configurable 2.4 GHz channel space are left to the
 * target's native band support.
 */
bool wifiChannelAllowed(uint8_t channel);

/**
 * @brief Maps a disallowed 2.4 GHz channel to the configured first channel.
 */
uint8_t wifiConstrainChannel(uint8_t channel);

/**
 * @brief Finds the next allowed channel index in a feature-specific list.
 * @return channel count when the list contains no allowed 2.4/5 GHz channel.
 */
size_t wifiNextAllowedChannelIndex(
    const uint8_t *channels, size_t channelCount, size_t startIndex, int direction = 1
);

/**
 * @brief Returns channel 6 when allowed, otherwise the first configured 2.4 GHz channel.
 */
uint8_t wifiPreferredApChannel();

/**
 * @brief tries to connect to min(found_networks, maxSearch) networks
 * using stored passwords
 * @note known open networks are stored with an empty password and joined without one
 */
void wifiConnectTask(void *pvParameters);

/**
 * @brief Ensures esp_netif and the default event loop are initialized (idempotent)
 */
void ensureWifiPlatform();

// private
/**
 * @brief Connects to wifiNetwork
 */
bool _wifiConnect(const String &ssid, int encryption, int32_t channel = 0, const uint8_t* bssid = nullptr);
bool _connectToWifiNetwork(const String &ssid, const String &pwd, int32_t channel = 0, const uint8_t* bssid = nullptr);

/**
 * @brief sets up wifi in AP mode
 * @note wifi.mode should be set before calling the method
 */
bool _setupAP();

void updateTimezoneTask(void *pvParameters);

#endif
