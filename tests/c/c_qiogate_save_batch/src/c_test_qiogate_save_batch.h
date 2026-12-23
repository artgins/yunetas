/****************************************************************************
 *          C_TEST_QIOGATE_SAVE_BATCH.H
 *
 *          GClass to test that a C_QIOGATE says when a message is in the disk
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
GOBJ_DECLARE_GCLASS(C_TEST_QIOGATE_SAVE_BATCH);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_qiogate_save_batch(void);

extern int test_qiogate_save_batch_failed;    // checks that failed

#ifdef __cplusplus
}
#endif
