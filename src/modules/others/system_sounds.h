#ifndef __BRUCE_SYSTEM_SOUNDS_H__
#define __BRUCE_SYSTEM_SOUNDS_H__

/*
 * Short buzzer feedback for UI/system events.
 * Enabled by systemSoundsEnabled (Config > Audio) and the main soundEnabled switch.
 */

// Menu cursor moved
void soundSystemNavigate();

// Item selected (SEL)
void soundSystemConfirm();

// Going back (ESC)
void soundSystemBack();

// Power-on jingle, played when no custom boot sound is set
void soundSystemBoot();

// Power-off jingle, played before power off / deep sleep
void soundSystemShutdown();

#endif
