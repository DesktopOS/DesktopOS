/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   lwIP hooks
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <lwip/arch.h>

#ifdef __cplusplus
extern "C" {
#endif

struct netif;
struct pbuf;

// Called for every DHCP option lwIP does not interpret itself; records the DNS servers an
// acknowledgement names. Defined in interface.cpp.
void desktopDhcpOption(struct netif *netif, u8_t type, u8_t option, u8_t length, struct pbuf *pbuf,
                       u16_t offset);

#ifdef __cplusplus
}
#endif
