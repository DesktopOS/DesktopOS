/*
 * There is no routing table. The one routing-socket message net80211 sends, the 802.11 information
 * on joining a network, goes to the interface's link hook like a link change.
 */
#ifndef _NET_ROUTE_H_
#define _NET_ROUTE_H_
struct rtentry;
struct ifnet;
struct if_ieee80211_data;
void rtm_80211info(struct ifnet *, struct if_ieee80211_data *);
#endif
