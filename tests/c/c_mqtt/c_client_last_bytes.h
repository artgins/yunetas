/****************************************************************************
 *          C_CLIENT_LAST_BYTES.H
 *
 *          Driver of the test of the last bytes of a C client of C_PROT_MQTT2.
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
GOBJ_DECLARE_GCLASS(C_CLIENT_LAST_BYTES);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_client_last_bytes(void);


#ifdef __cplusplus
}
#endif
