
// Frank Vader / Display-G rotation. Same 16-bit word framing as the init table.

  #define FV_WR_CMD16(v) do { begin_tft_write(); DC_C; tft_Write_16((uint16_t)(v)); DC_D; end_tft_write(); } while (0)
  #define FV_WR_DAT16(v) do { begin_tft_write(); DC_D; tft_Write_16((uint16_t)(v)); end_tft_write(); } while (0)

  FV_WR_CMD16(TFT_MADCTL);
  rotation = m % 8;
  switch (rotation) {
    case 0:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MX);
      _width  = _init_width;
      _height = _init_height;
      break;
    case 1:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MV);
      _width  = _init_height;
      _height = _init_width;
      break;
    case 2:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MY);
      _width  = _init_width;
      _height = _init_height;
      break;
    case 3:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MV | TFT_MAD_MX | TFT_MAD_MY);
      _width  = _init_height;
      _height = _init_width;
      break;
    case 4:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MX | TFT_MAD_MY);
      _width  = _init_width;
      _height = _init_height;
      break;
    case 5:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MV | TFT_MAD_MX);
      _width  = _init_height;
      _height = _init_width;
      break;
    case 6:
      FV_WR_DAT16(TFT_MAD_BGR);
      _width  = _init_width;
      _height = _init_height;
      break;
    case 7:
      FV_WR_DAT16(TFT_MAD_BGR | TFT_MAD_MV | TFT_MAD_MY);
      _width  = _init_height;
      _height = _init_width;
      break;
  }

  #undef FV_WR_DAT16
  #undef FV_WR_CMD16
