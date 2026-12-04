/****************************************************************************
 *          C_TEST38_LONG_CLAIM.H
 *
 *          Driver GClass for test38_long_claim: two POST /auth/login whose token
 *          carries a username and an email of more than 255 bytes in
 *          multibyte characters; both must be answered 200, whole.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C" {
#endif

GOBJ_DECLARE_GCLASS(C_TEST38_LONG_CLAIM);

PUBLIC int register_c_test38_long_claim(void);

#ifdef __cplusplus
}
#endif
