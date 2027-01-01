/****************************************************************************
 *          document_paths.h
 *
 *          The patterns of a configuration against the path of a document
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

//  Does a pattern of the list match the path of a document (from the root of
//  its source, with no / first)?
//
//      "*.md"          no /: the name of the file, in any directory
//      "docs/*.md"     with /: the whole path, and * goes through directories
//      "/docs/*.md"    with / first: the whole path, and * stays in its directory
PUBLIC BOOL path_matches_patterns(
    json_t *jn_patterns,    // not owned, a list of strings
    const char *path
);

//  Is the document served? It is when a pattern of `include` matches it, no
//  one of `exclude` does, and no part of its path is hidden (.name).
PUBLIC BOOL path_is_served(
    json_t *jn_include,     // not owned, a list of strings
    json_t *jn_exclude,     // not owned, a list of strings
    const char *path
);

#ifdef __cplusplus
}
#endif
