/****************************************************************************
 *          document_paths.c
 *
 *          The patterns of a configuration against the path of a document
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <fnmatch.h>

#include "document_paths.h"

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL path_matches_patterns(json_t *jn_patterns, const char *path)
{
    const char *name = strrchr(path, '/');
    name = name? name + 1 : path;

    size_t idx; json_t *jn_pattern;
    json_array_foreach(jn_patterns, idx, jn_pattern) {
        const char *pattern = json_string_value(jn_pattern);
        if(empty_string(pattern)) {
            continue;
        }
        int ret;
        if(pattern[0] == '/') {
            ret = fnmatch(pattern + 1, path, FNM_PATHNAME);
        } else if(strchr(pattern, '/')) {
            ret = fnmatch(pattern, path, 0);
        } else {
            ret = fnmatch(pattern, name, 0);
        }
        if(ret == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL path_is_served(json_t *jn_include, json_t *jn_exclude, const char *path)
{
    if(empty_string(path) || path[0] == '.' || strstr(path, "/.")) {
        return FALSE;
    }
    return path_matches_patterns(jn_include, path) && !path_matches_patterns(jn_exclude, path);
}
