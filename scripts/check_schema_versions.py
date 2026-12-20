#!/usr/bin/env python3
"""
Check that a treedb schema whose content changed has a higher
schema_version.

A yuno opens its treedb with C_TREEDB, which keeps the schema in use in a
file of the store (the dynamic schema). The schema of the binary, the
literal of a treedb_schema_<db>.c, replaces that file only when its
schema_version is higher. When the number is the same and the content is
not, the schema of the binary is NOT applied: at every start the yuno logs
the WARNING "Schema from C has the schema_version of the dynamic schema in
use but another content", and it runs with the schema of the store. A new
store takes the schema of the binary, so a test that starts from an empty
store does not see the mistake. In 7.34.45 the realms of the agent got a
persistent column and the same schema_version: the column was not
persistent on any node that already had a store.

For each tracked treedb_schema_*.c, the literal of the working tree (or of
--at) is compared with the literal at a git reference, the last tag by
default, without the blanks of its layout. If they differ, its
schema_version must be higher than at the reference. A file that is new
since the reference is not compared. To hold a change back on purpose
(the runtime must not use it yet), name the file with --allow: every node
then logs that WARNING until the schema_version goes up.

Usage:
    python3 scripts/check_schema_versions.py                    # against the last tag
    python3 scripts/check_schema_versions.py --since=7.34.44
    python3 scripts/check_schema_versions.py --since=7.34.44 --at=7.34.45
    python3 scripts/check_schema_versions.py --allow=yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c

Exit 0 when every changed schema has a higher schema_version, 1 when one
does not (each one named), 2 when git or a file cannot be read.

Copyright (c) 2026, ArtGins.
All Rights Reserved.
"""
import argparse
import os
import re
import subprocess
import sys

LITERAL = re.compile(r'static\s+char\s+(treedb_schema_\w+)\s*\[\]\s*=\s*"\\\n(.*?)\n";', re.S)
SCHEMA_VERSION = re.compile(r"'schema_version'\s*:\s*'?(\d+)'?")


def git(root, *args):
    """The output of a git command, or None when it fails"""
    r = subprocess.run(["git", "-C", root] + list(args), capture_output=True, text=True)
    if r.returncode != 0:
        return None
    return r.stdout


def literal_of(text):
    """(name, normalized literal, schema_version) of the first schema
    literal of a file, or None"""
    m = LITERAL.search(text)
    if not m:
        return None
    body = m.group(2)
    body = re.sub(r"\\n\\\s*$", "", body, flags=re.M)     # the \n\ of each line
    normalized = re.sub(r"\s+", " ", body).strip()
    v = SCHEMA_VERSION.search(body)
    return m.group(1), normalized, int(v.group(1)) if v else None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0].strip())
    parser.add_argument("--since", help="the git reference to compare with (default: the last tag)")
    parser.add_argument("--at", help="a git reference to check instead of the working tree")
    parser.add_argument("--allow", action="append", default=[],
        help="a schema file whose change is held back on purpose (repeatable)")
    args = parser.parse_args()

    root = git(os.path.dirname(os.path.abspath(__file__)), "rev-parse", "--show-toplevel")
    if root is None:
        print("ERROR: not inside a git repository")
        return 2
    root = root.strip()

    since = args.since
    if not since:
        since = git(root, "describe", "--tags", "--abbrev=0", args.at or "HEAD")
        if since is None:
            print("ERROR: no tag to compare with; give --since")
            return 2
        since = since.strip()
    if git(root, "rev-parse", "--verify", "--quiet", since + "^{commit}") is None:
        print("ERROR: '%s' is not a git reference" % since)
        return 2
    if args.at and git(root, "rev-parse", "--verify", "--quiet", args.at + "^{commit}") is None:
        print("ERROR: '%s' is not a git reference" % args.at)
        return 2

    listed = git(root, "ls-files", "*treedb_schema_*.c") if not args.at else \
        git(root, "ls-tree", "-r", "--name-only", args.at)
    if listed is None:
        print("ERROR: cannot list the files of the repository")
        return 2
    paths = sorted(p for p in listed.split("\n")
        if p and re.fullmatch(r"treedb_schema_\w+\.c", os.path.basename(p)))
    allowed = {os.path.normpath(p) for p in args.allow}

    failed = 0
    for path in paths:
        if args.at:
            text = git(root, "show", "%s:%s" % (args.at, path))
        else:
            try:
                with open(os.path.join(root, path), encoding="utf-8") as f:
                    text = f.read()
            except OSError as e:
                print("ERROR: %s: %s" % (path, e))
                return 2
        if text is None:
            print("ERROR: %s: cannot read it at %s" % (path, args.at))
            return 2
        now = literal_of(text)
        if now is None or now[2] is None:
            print("ERROR: %s: no schema literal with a schema_version" % path)
            return 2

        old_text = git(root, "show", "%s:%s" % (since, path))
        if old_text is None:
            print("new   %s: schema_version %d (not at %s)" % (path, now[2], since))
            continue
        old = literal_of(old_text)
        if old is None or old[2] is None:
            print("new   %s: schema_version %d (no literal at %s)" % (path, now[2], since))
            continue

        if now[1] == old[1]:
            print("ok    %s: unchanged, schema_version %d" % (path, now[2]))
        elif now[2] > old[2]:
            print("ok    %s: changed, schema_version %d -> %d" % (path, old[2], now[2]))
        elif os.path.normpath(path) in allowed:
            print("held  %s: changed, schema_version stays %d (--allow: every node logs the WARNING)" % (
                path, now[2]))
        else:
            print("FAIL  %s: the literal changed since %s and its schema_version is %d (%d at %s): "
                "raise it, or the nodes that have a store keep the old schema" % (
                path, since, now[2], old[2], since))
            failed += 1

    if failed:
        print("%d schema(s) changed without a higher schema_version" % failed)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
