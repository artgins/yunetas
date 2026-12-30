/****************************************************************************
 *          C_PACKET_EDGES.H
 *
 *          Driver of the test of the edges of the packets of C_PROT_MQTT2,
 *          client and server, on a fake transport.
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
 *              Constants
 ***************************************************************/
#define EDGES_PASSWORD  "ZZZZZZZZZZZZZZZZZZZZ"   // the main looks for it in the log

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_PACKET_EDGES);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_packet_edges(void);


#ifdef __cplusplus
}
#endif
