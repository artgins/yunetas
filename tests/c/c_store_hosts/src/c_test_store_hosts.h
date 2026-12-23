/****************************************************************************
 *          C_TEST_STORE_HOSTS.H
 *
 *          GClass to test the gclasses that create a C_TRANGER of their own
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
GOBJ_DECLARE_GCLASS(C_TEST_STORE_HOSTS);

#define STORES_PATH     "/tmp/test_c_store_hosts"
#define KEYS_FILE       STORES_PATH "/keys/mydb.keys"
#define LATE_KEYS_FILE  STORES_PATH "/keys/late.keys"
#define GROUPS_DIR      STORES_PATH "/keys/mydb.groups"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_store_hosts(void);

extern int test_store_hosts_failed;     // checks that failed

#ifdef __cplusplus
}
#endif
