/****************************************************************************
 *          C_CLOSED_IN_SEND.H
 *
 *          Driver of the test of a connection that a send of C_PROT_MQTT2
 *          closes on the spot, on a fake transport.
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
GOBJ_DECLARE_GCLASS(C_CLOSED_IN_SEND);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_closed_in_send(void);


#ifdef __cplusplus
}
#endif
