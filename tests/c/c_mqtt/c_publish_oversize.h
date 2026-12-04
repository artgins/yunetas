/****************************************************************************
 *          C_PUBLISH_OVERSIZE.H
 *
 *          Driver of the test of the PUBLISH a broker does not send to a
 *          subscriber because it is past its Maximum Packet Size.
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
GOBJ_DECLARE_GCLASS(C_PUBLISH_OVERSIZE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_publish_oversize(void);


#ifdef __cplusplus
}
#endif
