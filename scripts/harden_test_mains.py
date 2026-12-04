#!/usr/bin/env python3
"""
harden_test_mains.py -- OPEN-D: the verdict of a test main must not hang on
a sum.

Four mechanical rewrites over the C test trees (tests/c, performance/c,
stress/c), and nothing else:

  1. A statement `test_json(NULL);` whose answer is thrown away becomes
     `discard_expected_results();` (same frees, no verdict, no count).

  2. In main(), a `return` of the accumulated int becomes
     `return test_exit_code(<int>);`:
         return result<0?-1:0;         return result;
         return result==0?0:-1;        return result==0?0:1;
     (same forms with `global_result`).  The last three are rewritten only
     in a file that calls test_json()/test_json_file()/test_list(): they
     already fail on a positive number, what they lack is the count.

  3. In main(), `return s_result + result;` (two ints, a sum again) becomes
     `return (s_result != 0 || result != 0)? -1 : 0;`.

  4. A forked child that ends with `_exit(result < 0? 1 : 0);` ends with
     `_exit(test_exit_code(result) < 0? 1 : 0);`.

Usage:
    harden_test_mains.py [--check] ROOT     # ROOT: the yunetas checkout

--check writes nothing and exits 1 if a file would change or is listed under
REVIEW.  REVIEW is a file the script cannot rewrite, to edit by hand:
  - it calls test_json()/test_json_file()/test_list() and its main() got no
    test_exit_code();
  - or its main() returns a sum of ints (`return a_result + b_result;`).
"""
import os
import re
import sys

TREES = ("tests/c", "performance/c", "stress/c")

RE_DISCARD = re.compile(r'^([ \t]*)test_json\(NULL\);', re.M)
RE_MAIN = re.compile(r'^(?:PUBLIC |static )?int main\s*\([^)]*\)\s*\{', re.M)
RE_RETURN = re.compile(r'^([ \t]*)return\s+([^;]*);', re.M)
RE_VERDICT = re.compile(
    r'^(result|global_result)'
    r'(<0\?-1:0|==0\?0:-1|==0\?0:1)?$'
)
RE_SUM = re.compile(r'^s_result\+result$')
RE_ANY_SUM = re.compile(r'^\w*result\w*(\+\w*result\w*)+$')
RE_CHILD = re.compile(
    r'\b_exit\(\s*(result|global_result)\s*<\s*0\s*\?\s*1\s*:\s*0\s*\)'
)
RE_CHECKS = re.compile(r'\btest_(?:json|json_file|list)\s*\(')


def rewrite_main(text):
    """
    Return (new_text, n, sums): the verdict returns of every main()
    rewritten, and how many returns of a sum are left.
    """
    count = 0
    sums = 0
    uses_checks = bool(RE_CHECKS.search(text))
    pos = 0
    out = []
    for m in RE_MAIN.finditer(text):
        end = re.compile(r'^\}', re.M).search(text, m.end())
        if not end:
            continue
        body = text[m.end():end.start()]

        def repl(r):
            nonlocal count, sums
            expr = re.sub(r'\s+', '', r.group(2))
            if RE_SUM.match(expr):
                count += 1
                return "%sreturn (s_result != 0 || result != 0)? -1 : 0;" % r.group(1)
            if RE_ANY_SUM.match(expr):
                sums += 1
                return r.group(0)
            v = RE_VERDICT.match(expr)
            if not v:
                return r.group(0)
            if v.group(2) != "<0?-1:0" and not uses_checks:
                # already fails on any non-zero, and counts nothing of testing.c
                return r.group(0)
            count += 1
            return "%sreturn test_exit_code(%s);" % (r.group(1), v.group(1))

        out.append(text[pos:m.end()])
        out.append(RE_RETURN.sub(repl, body))
        pos = end.start()
    out.append(text[pos:])
    return "".join(out), count, sums


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    check = "--check" in sys.argv[1:]
    if len(args) != 1:
        sys.stderr.write(__doc__)
        return 2
    root = args[0]

    changed = []
    review = []
    n_discard = 0
    n_verdict = 0
    for tree in TREES:
        for dirpath, dirnames, filenames in os.walk(os.path.join(root, tree)):
            dirnames[:] = sorted(d for d in dirnames if d != "build")
            for name in sorted(filenames):
                if not name.endswith((".c", ".h")):
                    continue
                path = os.path.join(dirpath, name)
                with open(path, encoding="utf-8", errors="surrogateescape") as f:
                    text = f.read()
                new, d = RE_DISCARD.subn(r'\1discard_expected_results();', text)
                new, c = RE_CHILD.subn(r'_exit(test_exit_code(\1) < 0? 1 : 0)', new)
                new, v, sums = rewrite_main(new)
                v += c
                n_discard += d
                n_verdict += v
                rel = os.path.relpath(path, root)
                if RE_MAIN.search(new) and RE_CHECKS.search(new) and \
                        "test_exit_code(" not in new:
                    review.append(rel + " (checks of testing.c, no test_exit_code)")
                elif sums:
                    review.append(rel + " (main returns a sum)")
                if new != text:
                    changed.append("%s (discard %d, verdict %d)" % (rel, d, v))
                    if not check:
                        with open(path, "w", encoding="utf-8", errors="surrogateescape") as f:
                            f.write(new)

    for line in changed:
        print("CHANGED " + line)
    for rel in review:
        print("REVIEW  " + rel)
    print("files %d, discard %d, verdict %d, review %d" % (
        len(changed), n_discard, n_verdict, len(review)
    ))
    if check and (changed or review):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
