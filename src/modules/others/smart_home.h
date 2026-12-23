#ifndef __SMART_HOME_H__
#define __SMART_HOME_H__

// Home Assistant panel: lists entities from /bruise/home.txt with live
// states (HA REST API) and toggles the selected entity.
// Config in /bruise/homeassistant.txt (url=..., token=...).
void smart_home_panel();

#endif
