/****************************************************************************
 *          NOFILE_MODEL.H
 *
 *          The limit of open files of the process, as the test gives it
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/resource.h>
#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The limit the process "inherits": a hard limit above fs.nr_open, and a
 *  soft limit that is the hard one, or 1024 with `soft_low`.
 *  Return -1 if fs.nr_open cannot be read (printed).
 */
PUBLIC int nofile_model_init(BOOL soft_low);

PUBLIC unsigned long long nofile_model_nr_open(void);       // fs.nr_open of the machine
PUBLIC unsigned long long nofile_model_inherited(void);     // the hard limit inherited
PUBLIC void nofile_model_get(struct rlimit *rl);            // the limit now
PUBLIC int nofile_model_refused(void);                      // setrlimit() refused so far

#ifdef __cplusplus
}
#endif
