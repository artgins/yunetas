/****************************************************************************
 *          C_CLOSED_INSIDE.H
 *
 *          Driver of the test of a connection that is closed inside what
 *          its own gobj writes or publishes, on a fake bottom.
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
GOBJ_DECLARE_GCLASS(C_CLOSED_INSIDE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_closed_inside(void);


#ifdef __cplusplus
}
#endif
