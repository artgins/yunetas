/****************************************************************************
 *          c_perf_replica.h
 *          Perf_replica GClass.
 *
 *          One of the three processes of perf_replica: the yuno of the
 *          store, the archive_sender or the archive_keeper. It says each
 *          second what the process used, and what the replica lacked.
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
GOBJ_DECLARE_GCLASS(C_PERF_REPLICA);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_perf_replica(void);
PUBLIC void perf_replica_answered(json_int_t stored_t, BOOL even);  // see main.c, the wrap of the report

#ifdef __cplusplus
}
#endif
