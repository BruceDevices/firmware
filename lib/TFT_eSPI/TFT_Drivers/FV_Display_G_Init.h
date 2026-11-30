// Waveshare-style 3.5" 480x320 SPI "Display-G" ILI9486 init.
// Command and data words are 16-bit wide (RPI_DISPLAY_TYPE / CMD_BITS=16).
// Sequence ported from goodtft/LCD-show usr/fbcp-ili9341/ili9486.cpp:
// InitILI9486() with DISPLAY_SPI_BUS_IS_16BITS_WIDE.
//
// Hardware reset is done by TFT_eSPI before this block (TFT_RST 18).
// Main.cpp clears the screen after tft.init().

{
  #define FV_WR_CMD16(v) do { begin_tft_write(); DC_C; tft_Write_16((uint16_t)(v)); DC_D; end_tft_write(); } while (0)
  #define FV_WR_DAT16(v) do { begin_tft_write(); DC_D; tft_Write_16((uint16_t)(v)); end_tft_write(); } while (0)

  // Interface Mode Control
  FV_WR_CMD16(0x00B0);
  FV_WR_DAT16(0x0000);

  // Sleep out
  FV_WR_CMD16(0x0011);
  delay(120);

  // Pixel Format: 16 bits/pixel
  FV_WR_CMD16(0x003A);
  FV_WR_DAT16(0x0055);

  // Inversion OFF. Matches the LCD-show default. The inherited
  // TFT_INVERSION_ON from the ST7789 base env is unflagged in
  // boards/frank_vader.ini so this setting stays in force.
  FV_WR_CMD16(0x0020);

  // Power control. The first revision of this table was missing these,
  // which can leave the panel dark even though the ESP32 is running.
  FV_WR_CMD16(0x00C0);
  FV_WR_DAT16(0x0009);
  FV_WR_DAT16(0x0009);
  FV_WR_CMD16(0x00C1);
  FV_WR_DAT16(0x0041);
  FV_WR_DAT16(0x0000);
  FV_WR_CMD16(0x00C2);
  FV_WR_DAT16(0x0033);
  FV_WR_CMD16(0x00C5);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0036);

  // MADCTL. Final orientation is applied in FV_Display_G_Rotation.h.
  FV_WR_CMD16(0x0036);
  FV_WR_DAT16(0x0028);

  // Positive gamma
  FV_WR_CMD16(0x00E0);
  FV_WR_DAT16(0x003F);
  FV_WR_DAT16(0x0025);
  FV_WR_DAT16(0x001C);
  FV_WR_DAT16(0x001E);
  FV_WR_DAT16(0x0028);
  FV_WR_DAT16(0x002A);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0032);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0035);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x003F);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0018);
  FV_WR_DAT16(0x000C);

  // Negative gamma
  FV_WR_CMD16(0x00E1);
  FV_WR_DAT16(0x003F);
  FV_WR_DAT16(0x0027);
  FV_WR_DAT16(0x001C);
  FV_WR_DAT16(0x001E);
  FV_WR_DAT16(0x0025);
  FV_WR_DAT16(0x002A);
  FV_WR_DAT16(0x002E);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0032);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x0034);
  FV_WR_DAT16(0x0035);
  FV_WR_DAT16(0x002F);
  FV_WR_DAT16(0x003F);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0018);
  FV_WR_DAT16(0x000C);

  // Display Function Control: 4-line, normal scan, 59 Hz interval
  FV_WR_CMD16(0x00B6);
  FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0002);
  FV_WR_DAT16(0x003B);

  // Sleep out and display on
  FV_WR_CMD16(0x0011);
  delay(120);
  FV_WR_CMD16(0x0029);
  delay(120);

  // Idle mode off, normal display mode on
  FV_WR_CMD16(0x0038);
  FV_WR_CMD16(0x0013);

  #undef FV_WR_CMD16
  #undef FV_WR_DAT16
}
