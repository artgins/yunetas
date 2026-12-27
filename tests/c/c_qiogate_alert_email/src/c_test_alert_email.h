/****************************************************************************
 *          C_TEST_ALERT_EMAIL.H
 *
 *          GClass to test the email of the queue alert of C_QIOGATE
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
GOBJ_DECLARE_GCLASS(C_TEST_ALERT_EMAIL);

/*
 *  A wrong result found by the driver
 */
extern int test_alert_email_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_alert_email(void);

#ifdef __cplusplus
}
#endif
