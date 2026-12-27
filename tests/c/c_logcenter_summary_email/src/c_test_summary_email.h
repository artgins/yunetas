/****************************************************************************
 *          C_TEST_SUMMARY_EMAIL.H
 *
 *          Driver of the logcenter test: its summary email with the link of
 *          the emailsender down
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
#define LOGCENTER_PORT  24336
#define LOGCENTER_URL   "udp://127.0.0.1:24336"

#define WORK_DIR        "/tmp/c_logcenter_summary_email"
#define DOMAIN_DIR      "test"
#define TEST_PORT       "7917"
#define LOG_NAME        "logcenter.log"
#define LOG_FILE        WORK_DIR "/" DOMAIN_DIR "/logs/" LOG_NAME

extern int test_summary_email_failed;

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_SUMMARY_EMAIL);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_summary_email(void);


#ifdef __cplusplus
}
#endif
