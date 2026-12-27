/****************************************************************************
 *          C_TEST_EMAIL_WAITS.H
 *
 *          Driver of the email_waits test of webstats: its reports with the
 *          link of the emailsender down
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
#define BASE            "/tmp/test_webstats_email_waits"
#define TEST_PORT       "7918"      // the raw server of the emailsender
#define RDAP_PORT       7919        // a registry that never answers
#define RDAP_URL        "https://127.0.0.1:7919/ip/"
#define DAYS            14          // days in the access log: 2026-09-01 and the next ones

extern int test_email_waits_failed;

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_EMAIL_WAITS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_NEXT_REPORT);
GOBJ_DECLARE_EVENT(EV_PAUSE_WEBSTATS);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_email_waits(void);


#ifdef __cplusplus
}
#endif
