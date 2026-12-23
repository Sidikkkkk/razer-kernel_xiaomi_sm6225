/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Boeffla generic wakelock blocker driver v1.1.0
 * Author: andip71, 01.09.2017
 */

#ifndef _BOEFFLA_WL_BLOCKER_H
#define _BOEFFLA_WL_BLOCKER_H

#define BOEFFLA_WL_BLOCKER_VERSION	"1.1.0"

#define LIST_WL_DEFAULT			"qcom_rx_wakelock;wlan;wlan_wow_wl;wlan_extscan_wl;netmgr_wl;NETLINK"

#define LENGTH_LIST_WL			255
#define LENGTH_LIST_WL_DEFAULT		128
#define LENGTH_LIST_WL_SEARCH		(LENGTH_LIST_WL + LENGTH_LIST_WL_DEFAULT + 5)

#endif /* _BOEFFLA_WL_BLOCKER_H */
