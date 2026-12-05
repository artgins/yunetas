/****************************************************************************
 *          C_TEST_FILE_MODE.H
 *
 *          Driver of the logcenter test: the mode of its log file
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
#define LOGCENTER_PORT  24330
#define LOGCENTER_URL   "udp://127.0.0.1:24330"

#define WORK_DIR        "/tmp/c_logcenter_file_mode"
#define DOMAIN_DIR      "test"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_FILE_MODE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_file_mode(void);


#ifdef __cplusplus
}
#endif
