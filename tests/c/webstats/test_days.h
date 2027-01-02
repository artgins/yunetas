/****************************************************************************
 *          test_days.h
 *
 *          The days of a test whose run is about yesterday.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <time.h>

/***************************************************************************
 *  Write in bf, with a format of strftime(), the local day `back` days ago.
 *  Its noon is taken, so a change of hour does not move the day.
 ***************************************************************************/
static inline const char *test_day(int back, const char *format, char *bf, size_t bfsize)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    tm.tm_mday -= back;
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    mktime(&tm);
    strftime(bf, bfsize, format, &tm);
    return bf;
}
