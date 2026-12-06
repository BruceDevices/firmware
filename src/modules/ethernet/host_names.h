#ifndef __HOST_NAMES_H__
#define __HOST_NAMES_H__

#if !defined(LITE_VERSION)
#include "modules/wifi/scan_hosts.h"
#include <IPAddress.h>
#include <vector>

void resolveHostNames(std::vector<Host> &hosts, const IPAddress &dnsServer);
#endif

#endif
