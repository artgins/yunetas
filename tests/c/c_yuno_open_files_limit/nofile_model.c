/****************************************************************************
 *          NOFILE_MODEL.C
 *
 *          The limit of open files of the process, as the test gives it.
 *
 *          The test links with -Wl,--wrap=getrlimit,--wrap=setrlimit, and
 *          RLIMIT_NOFILE is answered here, by the rule of Linux
 *          (do_prlimit() in kernel/sys.c) for a process without
 *          CAP_SYS_RESOURCE:
 *              - a soft limit above the hard one: EINVAL;
 *              - a hard limit above fs.nr_open: EPERM, whatever the rest
 *                of the call asks, also when it only lowers the soft limit;
 *              - a hard limit above the one the process has: EPERM;
 *              - anything else is taken: lowering the hard limit is always
 *                allowed.
 *          fs.nr_open is the real one of the machine (/proc/sys/fs/nr_open,
 *          which is what the code under test reads), and the limit the
 *          process starts with is ABOVE it: 2147483584, what systemd gives a
 *          unit with LimitNOFILE=infinity, or twice fs.nr_open where
 *          fs.nr_open is that high. So the test needs neither root nor a
 *          sysctl, and the real limit of the process is never touched. The
 *          other resources go to the real functions.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "nofile_model.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SYSTEMD_INFINITY    2147483584ULL   // fs.nr_open as systemd raises it at boot

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
int __real_getrlimit(int resource, struct rlimit *rl);
int __wrap_getrlimit(int resource, struct rlimit *rl);
int __real_setrlimit(int resource, const struct rlimit *rl);
int __wrap_setrlimit(int resource, const struct rlimit *rl);

/***************************************************************************
 *              Data
 ***************************************************************************/
PRIVATE BOOL s_modelled = FALSE;
PRIVATE unsigned long long s_nr_open = 0;
PRIVATE unsigned long long s_inherited = 0;
PRIVATE struct rlimit s_limit;
PRIVATE int s_refused = 0;

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int nofile_model_init(BOOL soft_low)
{
    const char *path = "/proc/sys/fs/nr_open";
    char bf[NAME_MAX] = {0};
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        printf("%sERROR%s --> cannot open %s: %s\n", On_Red BWhite, Color_Off, path, strerror(errno));
        return -1;
    }
    ssize_t n = read(fd, bf, sizeof(bf) - 1);
    close(fd);
    if(n > 0) {
        bf[n] = 0;
        s_nr_open = strtoull(bf, NULL, 10);
    }
    if(s_nr_open == 0) {
        printf("%sERROR%s --> cannot read %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }

    s_inherited = (s_nr_open < SYSTEMD_INFINITY)? SYSTEMD_INFINITY : s_nr_open * 2;
    s_limit.rlim_max = (rlim_t)s_inherited;
    s_limit.rlim_cur = soft_low? 1024 : (rlim_t)s_inherited;
    s_refused = 0;
    s_modelled = TRUE;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC unsigned long long nofile_model_nr_open(void)
{
    return s_nr_open;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC unsigned long long nofile_model_inherited(void)
{
    return s_inherited;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void nofile_model_get(struct rlimit *rl)
{
    *rl = s_limit;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int nofile_model_refused(void)
{
    return s_refused;
}

/***************************************************************************
 *
 ***************************************************************************/
int __wrap_getrlimit(int resource, struct rlimit *rl)
{
    if(resource != RLIMIT_NOFILE || !s_modelled) {
        return __real_getrlimit(resource, rl);
    }
    *rl = s_limit;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
int __wrap_setrlimit(int resource, const struct rlimit *rl)
{
    if(resource != RLIMIT_NOFILE || !s_modelled) {
        return __real_setrlimit(resource, rl);
    }
    if(rl->rlim_cur > rl->rlim_max) {
        s_refused++;
        errno = EINVAL;
        return -1;
    }
    if((unsigned long long)rl->rlim_max > s_nr_open || rl->rlim_max > s_limit.rlim_max) {
        s_refused++;
        errno = EPERM;
        return -1;
    }
    s_limit = *rl;
    return 0;
}
