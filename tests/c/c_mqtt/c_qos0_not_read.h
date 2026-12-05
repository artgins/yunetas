/****************************************************************************
 *          C_QOS0_NOT_READ.H
 *
 *          Driver of the test of max_qos0_unwritten_bytes: the QoS 0
 *          messages to a subscriber that does not read are bounded.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_QOS0_NOT_READ);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_qos0_not_read(void);

#ifdef __cplusplus
}
#endif
