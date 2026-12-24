#include <sdkconfig.h>

#if CONFIG_IDF_TARGET_ESP32C5 || CONFIG_IDF_TARGET_ESP32C6
#include <esp_private/startup_internal.h>
#include <hal/modem_syscon_ll.h>

// A USB-Serial/JTAG reset (opening the port, flashing) resets the CPU but not the radio MACs.
// The Wi-Fi MAC then keeps writing received frames into the previous run's RX buffers, which
// corrupts the new heap and crashes later at random. Reset the MACs before the heap exists.
// Fixed upstream in ESP-IDF 90c4565 (https://github.com/espressif/esp-idf/issues/19223):
// drop this file once the bundled ESP-IDF includes that commit.
ESP_SYSTEM_INIT_FN(radio_boot_reset, CORE, BIT(0), 2) {
    modem_syscon_ll_reset_wifimac(&MODEM_SYSCON);
    modem_syscon_ll_reset_btmac(&MODEM_SYSCON);
    modem_syscon_ll_reset_btmac_apb(&MODEM_SYSCON);
    modem_syscon_ll_reset_zbmac(&MODEM_SYSCON);
    modem_syscon_ll_reset_zbmac_apb(&MODEM_SYSCON);
    return ESP_OK;
}
#endif
