/****************************************************************************
 *          C_TEST_DETAILS.H
 *
 *          Driver of the logcenter test: who, when and an example of each error of
 *          the summary, the previous summary, the filters of the log file, and
 *          EV_LOG_ERRORS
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
#define LOGCENTER_PORT  24338
#define LOGCENTER_URL   "udp://127.0.0.1:24338"

#define WORK_DIR        "/tmp/c_logcenter_details"
#define DOMAIN_DIR      "test"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_DETAILS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_details(void);


#ifdef __cplusplus
}
#endif
