/****************************************************************************
 *          C_TEST_UDP_REFUSED.H
 *
 *          Driver of the C_UDP test of a peer that refuses
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>
#include <c_udp.h>      // not in yunetas.h: C_UDP is not registered by the SDK

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  A host that no DNS can know: its label has more than 63 bytes, so no
 *  resolver asks the network for it
 */
#define LABEL_16            "abcdefghijklmnop"
#define URL_WITH_NO_HOST    "udp://" LABEL_16 LABEL_16 LABEL_16 LABEL_16 ".example:4000"

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_UDP_REFUSED);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_udp_refused(void);


#ifdef __cplusplus
}
#endif
