
// Frank Vader / Display-G init (Waveshare 3.5" RPi SPI panel clone).
//
// The Gowin FPGA on this panel is ILI9486 register compatible, but unlike a
// bare ILI9486 it expects every command and parameter as a 16-bit word and
// needs the vendor init table below. A generic ILI9486 init leaves the panel
// blank with the backlight on.

{
  #define FV_WR_CMD16(v) do { begin_tft_write(); DC_C; tft_Write_16((uint16_t)(v)); DC_D; end_tft_write(); } while (0)
  #define FV_WR_DAT16(v) do { begin_tft_write(); DC_D; tft_Write_16((uint16_t)(v)); end_tft_write(); } while (0)

  FV_WR_CMD16(0x0001); // SWRESET
  delay(150);

  FV_WR_CMD16(0x00B0); FV_WR_DAT16(0x0000);
  FV_WR_CMD16(0x0011); delay(255);
  FV_WR_CMD16(0x003A); FV_WR_DAT16(0x0055); // 16-bit/pixel
  FV_WR_CMD16(0x0036); FV_WR_DAT16(0x0028); // MV|BGR
  FV_WR_CMD16(0x00C2); FV_WR_DAT16(0x0044);

  FV_WR_CMD16(0x00C5);
  FV_WR_DAT16(0x0000); FV_WR_DAT16(0x0000);
  FV_WR_DAT16(0x0000); FV_WR_DAT16(0x0000);

  FV_WR_CMD16(0x00E0); // Positive gamma
  FV_WR_DAT16(0x000F); FV_WR_DAT16(0x001F); FV_WR_DAT16(0x001C); FV_WR_DAT16(0x000C);
  FV_WR_DAT16(0x000F); FV_WR_DAT16(0x0008); FV_WR_DAT16(0x0048); FV_WR_DAT16(0x0098);
  FV_WR_DAT16(0x0037); FV_WR_DAT16(0x000A); FV_WR_DAT16(0x0013); FV_WR_DAT16(0x0004);
  FV_WR_DAT16(0x0011); FV_WR_DAT16(0x000D); FV_WR_DAT16(0x0000);

  FV_WR_CMD16(0x00E1); // Negative gamma
  FV_WR_DAT16(0x000F); FV_WR_DAT16(0x0032); FV_WR_DAT16(0x002E); FV_WR_DAT16(0x000B);
  FV_WR_DAT16(0x000D); FV_WR_DAT16(0x0005); FV_WR_DAT16(0x0047); FV_WR_DAT16(0x0075);
  FV_WR_DAT16(0x0037); FV_WR_DAT16(0x0006); FV_WR_DAT16(0x0010); FV_WR_DAT16(0x0003);
  FV_WR_DAT16(0x0024); FV_WR_DAT16(0x0020); FV_WR_DAT16(0x0000);

  FV_WR_CMD16(0x00E2); // Additional gamma
  FV_WR_DAT16(0x000F); FV_WR_DAT16(0x0032); FV_WR_DAT16(0x002E); FV_WR_DAT16(0x000B);
  FV_WR_DAT16(0x000D); FV_WR_DAT16(0x0005); FV_WR_DAT16(0x0047); FV_WR_DAT16(0x0075);
  FV_WR_DAT16(0x0037); FV_WR_DAT16(0x0006); FV_WR_DAT16(0x0010); FV_WR_DAT16(0x0003);
  FV_WR_DAT16(0x0024); FV_WR_DAT16(0x0020); FV_WR_DAT16(0x0000);

  FV_WR_CMD16(0x0036); FV_WR_DAT16(0x0028);
  FV_WR_CMD16(0x0011); delay(120);
  FV_WR_CMD16(0x0029); delay(120);

  #undef FV_WR_DAT16
  #undef FV_WR_CMD16
}
