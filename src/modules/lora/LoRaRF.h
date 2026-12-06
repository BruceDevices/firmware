
// #ifndef __LORA_MENU_H__
// #define __LORA_MENU_H__
#ifndef __LORA_RF_H__
#define __LORA_RF_H__
#if !defined(LITE_VERSION)
#include "HWCDC.h"

// Radio objects shared between the LoRa chat and the Meshtastic
// module (modules/lora/MeshPoison.cpp); selection via the chat's
// "LoRa Radio" picker, persisted in /lora_settings.json.
class SPIClass;
class Module;
class SX1276;
class SX1262;
enum class LoRaRadioVariant { SX1276, SX1262 };
extern SPIClass *loraSpi;
extern Module *loraModule;
extern SX1276 *lora1276;
extern SX1262 *lora1262;
extern LoRaRadioVariant loraRadioVariant;

int getLoraIrqPin();
int getLoraBusyPin();
int getLoraResetPin();
int getLoraCsPin();
SPIClass *selectLoraSPIBus();
bool prepareBoardLoRaRadio();
void clearLoraRadio();

void lorachat();
void loraconf();
#endif
#endif
