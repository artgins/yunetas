#!/usr/bin/env python3
"""
verify_api_coverage.py — Check that every public C function is documented
in the mystmd migration and vice versa.

Strategy:
  - Each C header is considered the source of truth for a set of PUBLIC
    function declarations.
  - Each header may be split across several mystmd landing pages (e.g.
    `helpers.h` feeds api/helpers/file_system.md,
    api/helpers/string_helper.md, api/helpers/json_helper.md, …).
  - For every header, we aggregate the anchors from all the landings
    that claim to cover it, then compare against the header's PUBLIC set.

  - A function exported by the header but not anchored in ANY landing
    that covers that header is flagged as MISSING.
  - A function anchored in some landing that does not correspond to any
    header exported name is flagged as EXTRA (stale/removed).

This avoids the false positives you get from naive per-landing diffs
when several landings share a single header.
"""

from __future__ import annotations

import re
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DOCS = REPO / "docs" / "doc.yuneta.io"
KERNEL = REPO / "kernel" / "c"
MODULES = REPO / "modules" / "c"


# Each entry: header → list of landing pages that collectively should
# document every PUBLIC function in that header.
HEADER_TO_LANDINGS: dict[Path, list[str]] = {
    # ---- gobj-c: gobj.h is split by topic across the GObj API landings ----
    # NOTE: log/trace/memory/gbuffer/dl landings live in Logging or Helpers
    # sections and cover their own headers (glogger.h, gbmem.h, gbuffer.h,
    # dl_list.h), not gobj.h itself.
    KERNEL / "gobj-c/src/gobj.h": [
        "api/gobj/startup.md",
        "api/gobj/gclass.md",
        "api/gobj/creation.md",
        "api/gobj/attrs.md",
        "api/gobj/op.md",
        "api/gobj/events_state.md",
        "api/gobj/resource.md",
        "api/gobj/publish.md",
        "api/gobj/authz.md",
        "api/gobj/info.md",
        "api/gobj/stats.md",
        "api/gobj/node.md",
        "api/logging/trace.md",
    ],
    KERNEL / "gobj-c/src/gbuffer.h":    ["api/helpers/gbuffer.md"],
    KERNEL / "gobj-c/src/dl_list.h":    ["api/helpers/dl.md"],
    KERNEL / "gobj-c/src/gbmem.h":      ["api/helpers/memory.md"],
    KERNEL / "gobj-c/src/glogger.h":    ["api/logging/log.md"],

    # ---- gobj-c: helpers.h is split by topic across helper landings + the
    # daemon launcher landing (launch_daemon lives in helpers.h, not ydaemon.h).
    KERNEL / "gobj-c/src/helpers.h": [
        "api/helpers/file_system.md",
        "api/helpers/string_helper.md",
        "api/helpers/json_helper.md",
        "api/helpers/directory_walk.md",
        "api/helpers/time_date.md",
        "api/helpers/misc.md",
        "api/helpers/common_protocol.md",
        "api/helpers/url_parsing.md",
        "api/helpers/backtrace.md",
        "api/helpers/daemon_launcher.md",
    ],
    KERNEL / "gobj-c/src/replace_string.h": ["api/helpers/string_helper.md"],
    # kwid.h is only covered by helpers/kwid.md. The json_* helpers that
    # also appear in json_helper.md live in helpers.h, not kwid.h.
    KERNEL / "gobj-c/src/kwid.h":       ["api/helpers/kwid.md"],

    # ---- aux APIs ----
    KERNEL / "gobj-c/src/command_parser.h":  ["api/parsers/command_parser.md"],
    KERNEL / "gobj-c/src/stats_parser.h":    ["api/parsers/stats_parser.md"],
    KERNEL / "gobj-c/src/log_udp_handler.h": ["api/logging/log_udp_handler.md"],
    KERNEL / "gobj-c/src/rotatory.h":        ["api/logging/rotatory.md"],
    # testing.h is documented on its own page, plus the two timing helpers
    # (get/set_measure_times) that live on the yev_loop landing because they
    # are used to measure yev_loop event times.
    KERNEL / "gobj-c/src/testing.h":         ["api/testing/testing.md",
                                              "api/yev_loop/yev_loop.md"],

    # ---- http parser ----
    # llhttp.h is the upstream third-party parser header used internally;
    # it is not part of the Yuneta public API surface, so we do not verify
    # it. The public wrapper lives in ghttp_parser.h.
    KERNEL / "root-linux/src/ghttp_parser.h": ["api/helpers/http_parser.md"],

    # ---- istream (root-linux) ----
    KERNEL / "root-linux/src/istream.h":     ["api/helpers/istream.md"],

    # ---- daemon launcher (root-linux/ydaemon.h) ----
    KERNEL / "root-linux/src/ydaemon.h":     ["api/helpers/daemon_launcher.md"],

    # ---- timeranger2 ----
    KERNEL / "timeranger2/src/timeranger2.h": ["api/timeranger2/timeranger2.md"],
    KERNEL / "timeranger2/src/fs_watcher.h":  ["api/timeranger2/fs_watcher.md"],
    KERNEL / "timeranger2/src/tr_msg.h":      ["api/timeranger2/tr_msg.md"],
    KERNEL / "timeranger2/src/tr_msg2db.h":   ["api/timeranger2/tr_msg2db.md"],
    KERNEL / "timeranger2/src/tr_queue.h":    ["api/timeranger2/tr_queue.md"],
    KERNEL / "timeranger2/src/tr2_stats.h":   ["api/timeranger2/tr2_stats.md"],
    KERNEL / "timeranger2/src/tr2_ship.h":    ["api/timeranger2/tr2_ship.md"],
    KERNEL / "timeranger2/src/tr2_journal.h": ["api/timeranger2/tr2_journal.md"],
    KERNEL / "timeranger2/src/tr2_replica.h": ["api/timeranger2/tr2_replica.md"],
    KERNEL / "timeranger2/src/tr_treedb.h":   ["api/timeranger2/treedb.md"],

    # ---- runtime (root-linux): entry point, services, environment ----
    # manage_services.h and yunetas_register.h share the entry-point landing:
    # run_services/stop_services/yuno_shutdown and yunetas_register_c_core are
    # what main() calls around yuneta_entry_point().
    KERNEL / "root-linux/src/entry_point.h":         ["api/runtime/runtime_entry_point.md"],
    KERNEL / "root-linux/src/manage_services.h":     ["api/runtime/runtime_entry_point.md"],
    KERNEL / "root-linux/src/yunetas_register.h":    ["api/runtime/runtime_entry_point.md"],
    KERNEL / "root-linux/src/yunetas_environment.h": ["api/runtime/environment.md"],
    KERNEL / "root-linux/src/msg_ievent.h":          ["api/runtime/msg_ievent.md"],
    KERNEL / "root-linux/src/run_command.h":         ["api/runtime/run_command.md"],
    KERNEL / "root-linux/src/dbsimple.h":            ["api/runtime/dbsimple.md"],

    # ---- gclass headers (root-linux) ----
    # A gclass header exports its register_c_* and, as a rule, nothing else.
    # Those live together on the shared registration page, so every root-linux
    # gclass header maps to it: the sibling check in main() lets each header
    # claim its own register_c_* and ignore the others', and a gclass added to
    # root-linux without its entry here or on that page is caught.
    #
    # Three have a landing of their own that documents every function they
    # export (their register_c_* included):
    KERNEL / "root-linux/src/c_yuno.h":   ["api/runtime/yuno.md"],
    KERNEL / "root-linux/src/c_timer.h":  ["api/runtime/timer.md"],
    KERNEL / "root-linux/src/c_timer0.h": ["api/runtime/timer.md"],
    # c_authz.h also exports authz_checker/authentication_parser, surfaced on
    # the gobj Authorization page next to the gobj_authz* API.
    KERNEL / "root-linux/src/c_authz.h":             ["api/runtime/registration.md",
                                                      "api/gobj/authz.md"],
    KERNEL / "root-linux/src/c_assets.h":            ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_auth_bff.h":          ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_channel.h":           ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_counter.h":           ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_fs.h":                ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_gss_udp_s.h":         ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_idp_keycloak.h":      ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_ievent_cli.h":        ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_ievent_srv.h":        ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_iogate.h":            ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_mqiogate.h":          ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_node.h":              ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_ota.h":               ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_prot_http_cl.h":      ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_prot_http_sr.h":      ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_prot_raw.h":          ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_prot_tcp4h.h":        ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_pty.h":               ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_qiogate.h":           ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_resource2.h":         ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_task.h":              ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_task_authenticate.h": ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_task_manager.h":      ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_tcp.h":               ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_tcp_s.h":             ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_tranger.h":           ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_treedb.h":            ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_uart.h":              ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_udp.h":               ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_udp_s.h":             ["api/runtime/registration.md"],
    KERNEL / "root-linux/src/c_websocket.h":         ["api/runtime/registration.md"],

    # ---- modules (modules/c): console, mqtt and mbus ----
    # Each module page documents its gclasses and their register_c_*; the C
    # API of a module has pages of its own under modules/.
    MODULES / "console/src/c_editline.h":   ["modules/console.md",
                                             "modules/console_api.md"],
    MODULES / "console/src/help_ncurses.h": ["modules/console_api.md"],
    MODULES / "mqtt/src/c_prot_mqtt2.h":    ["modules/mqtt.md"],
    MODULES / "mqtt/src/c_mqtt_broker.h":   ["modules/mqtt.md"],
    MODULES / "mqtt/src/mqtt_util.h":       ["modules/mqtt_util.md"],
    MODULES / "mqtt/src/tr2q_mqtt.h":       ["modules/tr2q_mqtt.md"],
    MODULES / "mbus/src/c_prot_mbus_m.h":   ["modules/mbus.md"],
    MODULES / "mbus/src/mbus_telegram.h":   ["modules/mbus_telegram.md"],

    # ---- event loop & TLS ----
    KERNEL / "yev_loop/src/yev_loop.h":  ["api/yev_loop/yev_loop.md"],
    # ytls.h is the backend-agnostic API; the two backend selectors
    # (mbed_api_tls / openssl_api_tls) live in their backend headers but are
    # documented next to the ytls API on the same landing page.
    KERNEL / "ytls/src/ytls.h":          ["api/ytls/ytls.md"],
    KERNEL / "ytls/src/tls/mbedtls.h":   ["api/ytls/ytls.md"],
    KERNEL / "ytls/src/tls/openssl.h":   ["api/ytls/ytls.md"],
}


# Functions documented on a landing page but declared in a header that is NOT
# part of the verified surface (a header missing from the map above). These
# are intentional cross-references, not stale symbols, so they must not be
# flagged as EXTRA. They are still reported (see GLOBAL SUMMARY) so the list
# stays auditable. Empty since every root-linux header joined the map: the
# two entries it held (authz_checker, authentication_parser) are now matched
# against c_authz.h itself. Prefer mapping the header over adding an entry.
#
# Key: function name. Value: the header that actually declares it.
ALLOWED_EXTRAS: dict[str, str] = {
}


ANCHOR_RE = re.compile(r"^\(([a-zA-Z_][a-zA-Z0-9_]*)\)=\s*$", re.MULTILINE)

PUBLIC_RE = re.compile(
    r"""
    ^[ \t]*PUBLIC[ \t]+      # the PUBLIC macro
    (?:[\w*\s]+?)            # return type (non-greedy)
    \b([a-zA-Z_][a-zA-Z0-9_]*)[ \t]*\(   # function name followed by '('
    """,
    re.VERBOSE | re.MULTILINE,
)


def parse_anchors(path: Path) -> set[str]:
    if not path.exists():
        return set()
    return set(ANCHOR_RE.findall(path.read_text(encoding="utf-8")))


# A header's surface is not only its `PUBLIC` prototypes: it also carries
# `static inline` functions, and a consumer calls those exactly the same way.
# The guard does NOT require them to be documented -- 68 of them live across
# the verified headers and documenting them all is open work -- but when one IS
# documented it must be matched, not reported as a stale symbol. So they are
# parsed separately and used only to absolve an EXTRA.
STATIC_INLINE_RE = re.compile(
    r"""
    ^[ \t]*static[ \t]+inline[ \t]+   # the storage class
    (?:[\w*\s]+?)                      # return type (non-greedy)
    \b([a-zA-Z_][a-zA-Z0-9_]*)[ \t]*\(   # function name followed by '('
    """,
    re.VERBOSE | re.MULTILINE,
)


def parse_public_fns(path: Path) -> set[str]:
    if not path.exists():
        return set()
    # Skip `PUBLIC` as used for variables (rare). We require a '(' after
    # the name on the same line, which PUBLIC_RE already enforces.
    return set(PUBLIC_RE.findall(path.read_text(encoding="utf-8")))


def parse_static_inline_fns(path: Path) -> set[str]:
    if not path.exists():
        return set()
    return set(STATIC_INLINE_RE.findall(path.read_text(encoding="utf-8")))


@dataclass
class HeaderReport:
    header: Path
    landings: list[str]
    exported: set[str] = field(default_factory=set)
    documented: set[str] = field(default_factory=set)
    # Which landing each documented name came from (first match wins)
    doc_origin: dict[str, str] = field(default_factory=dict)

    @property
    def missing(self) -> set[str]:
        return self.exported - self.documented

    @property
    def extra(self) -> set[str]:
        return self.documented - self.exported


def main() -> int:
    # ---- caches --------------------------------------------------------
    header_exports: dict[Path, set[str]] = {}
    landing_anchors: dict[str, set[str]] = {}
    for header, landings in HEADER_TO_LANDINGS.items():
        header_exports.setdefault(header, parse_public_fns(header))
        for rel in landings:
            landing_anchors.setdefault(rel, parse_anchors(DOCS / rel))

    # ---- reverse map: landing → set of headers that claim it ----------
    landing_headers: dict[str, set[Path]] = defaultdict(set)
    # The first header that claims a landing owns its unclaimed anchors, so a
    # stale anchor on a shared page (the registration page is claimed by
    # every gclass header) is reported once, not once per sibling.
    landing_owner: dict[str, Path] = {}
    for header, landings in HEADER_TO_LANDINGS.items():
        for rel in landings:
            landing_headers[rel].add(header)
            landing_owner.setdefault(rel, header)

    reports: list[HeaderReport] = []
    allowed_hits: dict[str, str] = {}  # name -> landing it was documented on

    header_inlines: dict[Path, set[str]] = {
        h: parse_static_inline_fns(h) for h in HEADER_TO_LANDINGS
    }

    for header, landings in HEADER_TO_LANDINGS.items():
        rep = HeaderReport(header=header, landings=landings)
        rep.exported = set(header_exports[header])
        for rel in landings:
            for name in landing_anchors[rel]:
                # Only count the anchor as "documented by this header"
                # when the header actually exports the symbol. Otherwise
                # the anchor belongs to a sibling header that shares the
                # same landing and will be matched by that header's own
                # report — we must not flag it as EXTRA here.
                if name in rep.exported:
                    rep.documented.add(name)
                    rep.doc_origin.setdefault(name, rel)
                else:
                    # Check whether any sibling header (one that also maps to
                    # this landing) exports it. If yes, silently skip.
                    owned_by_sibling = any(
                        name in header_exports.get(h, set())
                        for h in landing_headers[rel] if h != header
                    )
                    if owned_by_sibling:
                        continue
                    # Intentional cross-reference to a symbol declared in an
                    # unverified header — allowed, but recorded for the audit.
                    if name in ALLOWED_EXTRAS:
                        allowed_hits.setdefault(name, rel)
                        continue
                    # A `static inline` of this header, documented on purpose.
                    # Part of the surface, invisible to PUBLIC_RE, and not
                    # required to be documented -- so it is neither MISSING
                    # nor EXTRA.
                    if name in header_inlines[header]:
                        continue
                    if header != landing_owner[rel]:
                        continue
                    # Otherwise it's a genuine EXTRA (stale/removed symbol),
                    # attributed to the first landing that documents it.
                    rep.documented.add(name)  # keep in set so EXTRA logic flags it
                    rep.doc_origin.setdefault(name, rel)
        reports.append(rep)

    # ---- per-header report ----
    total_exp = total_doc = total_matched = 0
    problems = 0

    for rep in reports:
        matched = rep.exported & rep.documented
        total_exp += len(rep.exported)
        total_doc += len(rep.documented)
        total_matched += len(matched)

        has_problem = bool(rep.missing or rep.extra)
        if has_problem:
            problems += 1

        tag = "OK" if not has_problem else "!!"
        print(f"\n=== [{tag}] {rep.header.relative_to(REPO)} ===")
        print(f"  exported: {len(rep.exported):>4}   documented: {len(rep.documented):>4}   matched: {len(matched):>4}")
        print(f"  covering landings:")
        for rel in rep.landings:
            print(f"    - {rel}")
        if rep.missing:
            print(f"  MISSING  ({len(rep.missing)}): in header, not in any covering landing")
            for name in sorted(rep.missing):
                print(f"      - {name}")
        if rep.extra:
            print(f"  EXTRA    ({len(rep.extra)}): in docs, not declared in header")
            for name in sorted(rep.extra):
                origin = rep.doc_origin.get(name, "?")
                print(f"      - {name}   ({origin})")

    print("\n" + "=" * 70)
    print("GLOBAL SUMMARY")
    print("=" * 70)
    print(f"  Headers checked:    {len(reports)}")
    print(f"  Headers w/ issues:  {problems}")
    print(f"  Total exported:     {total_exp}")
    print(f"  Total documented:   {total_doc}")
    print(f"  Matched:            {total_matched}")
    print(f"  Missing (gaps):     {sum(len(r.missing) for r in reports)}")
    print(f"  Extra (stale):      {sum(len(r.extra) for r in reports)}")
    if allowed_hits:
        print(f"  Allowed extras:     {len(allowed_hits)} "
              f"(documented cross-header, declared in an unverified header)")
        for name, rel in sorted(allowed_hits.items()):
            owner = ALLOWED_EXTRAS.get(name, "?")
            print(f"      - {name}   ({rel}; declared in {owner})")

    return 0 if problems == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
