/****************************************************************************
 *          C_TEST_LOW_DISK.H
 *
 *          Driver of the logcenter test: the email of a disk that is low, with
 *          the summary disabled
 *
 *          Copyright (c) 2027, ArtGins.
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
#define LOGCENTER_PORT  24339
#define LOGCENTER_URL   "udp://127.0.0.1:24339"

#define WORK_DIR        "/tmp/c_logcenter_low_disk"
#define DOMAIN_DIR      "test"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_LOW_DISK);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_low_disk(void);


#ifdef __cplusplus
}
#endif
