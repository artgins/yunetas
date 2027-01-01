/****************************************************************************
 *          c_document_source.h
 *          Document_source GClass.
 *
 *          Bring the documents of a source (a git repository, or a directory
 *          of the node) to memory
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
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_DOCUMENT_SOURCE);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DECLARE_STATE(ST_FETCHING);
GOBJ_DECLARE_STATE(ST_READING_CONTENTS);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_READ_SOURCE);
GOBJ_DECLARE_EVENT(EV_SOURCE_READ);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_document_source(void);

#ifdef __cplusplus
}
#endif
