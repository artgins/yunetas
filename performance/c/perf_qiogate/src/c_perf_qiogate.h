/****************************************************************************
 *          c_perf_qiogate.h
 *          Perf_qiogate GClass.
 *
 *          The driver of perf_qiogate: it sends messages to a C_QIOGATE
 *          and tells its bottom side (C_PERF_QSINK) when to ack them.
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
GOBJ_DECLARE_GCLASS(C_PERF_QIOGATE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_perf_qiogate(void);

#ifdef __cplusplus
}
#endif
