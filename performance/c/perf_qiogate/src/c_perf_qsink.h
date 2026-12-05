/****************************************************************************
 *          c_perf_qsink.h
 *          Perf_qsink GClass.
 *
 *          The bottom side of the C_QIOGATE of perf_qiogate: it takes the
 *          messages the gate sends and acks them when it is told to.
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
GOBJ_DECLARE_GCLASS(C_PERF_QSINK);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_PERF_ACK);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_perf_qsink(void);

#ifdef __cplusplus
}
#endif
