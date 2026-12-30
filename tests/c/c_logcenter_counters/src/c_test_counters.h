/****************************************************************************
 *          C_TEST_COUNTERS.H
 *
 *          Driver of the logcenter test: the lost records, and the counters of
 *          a new log file with the summary disabled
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
#define LOGCENTER_PORT  24337
#define LOGCENTER_URL   "udp://127.0.0.1:24337"

#define WORK_DIR        "/tmp/c_logcenter_counters"
#define DOMAIN_DIR      "test"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_COUNTERS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_counters(void);


#ifdef __cplusplus
}
#endif
