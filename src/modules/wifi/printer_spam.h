#ifndef __PRINTER_SPAM_H__
#define __PRINTER_SPAM_H__

#ifndef LITE_VERSION

/*
 * PrinterSpam - finds network printers via mDNS/subnet scan and prints
 * "YOU GOT PRANKED" on the selected one, 1x or 100x, in IPP (PDF), URF
 * (raster, renders even on printers with no PDF/PS support), or raw
 * PostScript/PCL/plain-text on port 9100. Also offers an "Info" mode that
 * queries the printer's model + supported document formats via IPP.
 *
 * WiFi is not handled inside this module: connect via the normal WiFi menu
 * first, PrinterSpam just uses the existing STA connection.
 *
 * Use only on your own or explicitly authorized network.
 *
 * Ported from the original Flipper-Zero-ESP32-Port FAP "print_prank" by
 * HDMI1online (github.com/HDMI1online/print_prank).
 */
void printerSpamMenu();

#endif // LITE_VERSION
#endif // __PRINTER_SPAM_H__
