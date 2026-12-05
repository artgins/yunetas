/****************************************************************************
 *          C_TEST_SEARCH_TAIL.H
 *
 *          Driver of the logcenter test: what search and tail answer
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
#define LOGCENTER_PORT  24304
#define LOGCENTER_URL   "udp://127.0.0.1:24304"

#define WORK_DIR        "/tmp/c_logcenter_search_tail"
#define DOMAIN_DIR      "test"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_SEARCH_TAIL);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_search_tail(void);


#ifdef __cplusplus
}
#endif
