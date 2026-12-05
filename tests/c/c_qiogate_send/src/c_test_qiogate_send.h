/****************************************************************************
 *          C_TEST_QIOGATE_SEND.H
 *
 *          GClass to test what a C_QIOGATE sends to its bottom side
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
GOBJ_DECLARE_GCLASS(C_TEST_QIOGATE_SEND);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_qiogate_send(void);

extern int test_qiogate_send_failed;    // checks that failed

#ifdef __cplusplus
}
#endif
