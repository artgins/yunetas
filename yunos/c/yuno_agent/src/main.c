/****************************************************************************
 *          Yuneta Agent Main
 *
 *          Copyright (c) 2014,2018 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_agent.h"

/***************************************************************************
 *                      Names
 ***************************************************************************/
#define APP_NAME        "yuneta_agent"
#define APP_DOC         \
"Yuneta Agent."\
"If you want to live in my kingdom, you have to play by the rules." \
"Otherwise, live as a standalone."

#define APP_VERSION     YUNETA_VERSION
#define APP_DATETIME    __DATE__ " " __TIME__
#define APP_SUPPORT     "<support at artgins.com>"

/*
 *  A message carries a file in base64 (install-binary, the install-tool
 *  of program_runner), and jansson reads that text into a buffer that
 *  doubles from 16 bytes: the largest block is the next power of two above
 *  the base64. A file of 128 MB is 171 MB of base64 and a block of 256 MB
 *  (7.34.31; up to 7.34.30 the 200 MB block took files up to some 96 MB).
 */
#define MEM_MAX_BLOCK           (512*1024*1024L)     // 512*M
#define MEM_MAX_SYSTEM_MEMORY   (4*1024*1024*1024L)  // 4*G

/***************************************************************************
 *                      Default config
 ***************************************************************************/
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'environment': {                                                \n\
        'realm_owner': '',                                          \n\
        'work_dir': '/yuneta',                                      \n\
        'domain_dir': 'realms/agent/agent'                          \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'yuno_role': '"APP_NAME"',                                  \n\
        'tags': ['yuneta', 'core']                                  \n\
    }                                                               \n\
}                                                                   \n\
";

/*
 *  The link to the controlcenter (`controlcenter_cli`) trusts ONLY the
 *  controlcenter's own certificate, `certs/controlcenter.crt`, whose key never
 *  leaves the controlcenter's machine, on its own port (`__output_url__`).
 *  Up to 7.30.3 it trusted `yuneta_agent.crt`, the certificate every agent
 *  serves, whose key every node holds. The old port stays served for the
 *  agents of before.
 *
 *  And the agent shows the controlcenter who it is with its OWN pair,
 *  `certs/yuneta_agent.{crt,key}` (made on each node, yuneta-agent-cert),
 *  presented as the client certificate of the link (mutual TLS, 7.30.10+):
 *  the controlcenter pins the node uuid to that key (accept-node).
 *
 *  The channels of 1991 and 1993 are ONE pool of 301, so a connection that
 *  never says anything holds a channel any local `ycommand` needs. Each is
 *  bounded twice, at 5 s: the TLS handshake (`timeout_tls_handshake` of
 *  C_TCP, 1993 only) and then the websocket upgrade (`timeout_handshake` of
 *  C_WEBSOCKET, both ports; its default is 30 s). Up to 7.30.16 a silent
 *  TLS connection held its channel for ever, and a silent plain one for
 *  30 s: some 10 connections a second kept the whole pool busy; now it
 *  takes some 60. A local `ycommand` upgrades in milliseconds.
 *
 *  A top-level `__json_config_variables__` has the scope of its own json
 *  text: these are replaced in THIS text when it is loaded, before the
 *  agent's json file is merged, so the input urls leave fixed -- no json
 *  file can open 1991 to the network or move 1993.
 *
 *  `__output_url__` is in `"global"`, as
 *  `controlcenter.__json_config_variables__`: that is replaced when the
 *  `controlcenter` service is created, AFTER the json file is merged (a deep
 *  merge, the file wins), so a node can point its agent at another
 *  controlcenter with the same key in its json file:
 *
 *      "global": {
 *          "controlcenter.__json_config_variables__": {
 *              "__output_url__": "yunetacontrol.com:1988"
 *          }
 *      }
 *
 *  A top-level `__json_config_variables__` in the json file reaches only
 *  that file: it changes nothing here.
 *
 *  The operator of a command the controlcenter forwards (7.30.9+): the
 *  agent does not take the `__username__` the controlcenter says, it
 *  verifies the operator assertion that comes with the command -- a token
 *  the controlcenter signs for THIS node (aud = its node uuid), with the key
 *  whose public half is `Authz.assertion_jwks` below -- and takes its `sub`.
 *  A command with none (a controlcenter without the key, a local user) is
 *  of `service_principal`, 'controlcenter'; a bad one is refused. The
 *  assertion's time is checked with a day of leeway: a box whose clock
 *  drifts (no NTP) must still take its controlcenter's commands; what binds
 *  an assertion is its audience. To take the controlcenter's word again:
 *  `"global": {"controlcenter.verify_operator": false}` in the json file.
 *
 *  The users and roles of this agent are agent22's too: agent22 opens this
 *  store as a read-only replica (`Authz.master` false, `authz_service`
 *  agent) and seeds nothing of its own. So a role for a service of
 *  agent22 is seeded HERE. Seven are, each granting one permission of
 *  agent22 and nothing else, for the account that deploys the nodes:
 *  `agent22-install-package` (install-package, install-stored-package and
 *  install-package-status) and `agent22-upgrade-agent` (7.32.5+),
 *  `agent22-upload-packages` (upload-package and list-stored-packages,
 *  7.34.18+: the deploy center pushes a package into the store of a node),
 *  `agent22-read-built-packages`
 *  (list-built-packages and read-built-package, 7.32.9+: the deploy center
 *  takes the packages that `yunetas package` made on a node that builds
 *  from source; list-built-yunos and read-built-yuno, 7.43.0+: the yunos
 *  of its registered projects), and `agent22-build-packages` (build-package and
 *  build-package-status, 7.32.10+: the deploy center has such a node make
 *  its package at a tag; check-projects and check-projects-status,
 *  7.37.2+: what the registered projects have against their remotes;
 *  build-projects, test-sdk and their status, 7.43.0+: it builds the last
 *  commit of those projects, and runs the tests of the SDK; the
 *  tag is the version the node runs after its
 *  next restart, its agents and its web server, so it is as much as
 *  upgrade-agent, and agent22 refuses a tag older than itself), and
 *  `agent22-restart-agent` (restart-agent, 7.34.21+: this agent restarts
 *  with the binary on disk, for a node that is up to date), and
 *  `agent22-set-leaf` (set-leaf, 7.34.40+: it closes or opens the node for
 *  a deploy center, the gate of this agent and its users, so it is as much
 *  as root over this agent). An eighth
 *  role is for a command of THIS agent: `agent-restart-agent22`
 *  (restart-agent22, 7.34.19+: on a node that builds from source the build
 *  puts the new agent22 on disk, agent22's upgrade-agent restarts this
 *  agent, and this agent restarts agent22). They grant
 *  nothing until a user is linked to them, and
 *  that is the node's: its json file names the user, the operator that the
 *  controlcenter asserts (the verified email of its login):
 *
 *      "Authz.initial_load": {
 *          "users": [
 *              {
 *                  "id": "deployer@example.com",
 *                  "roles": [
 *                      "roles^agent22-install-package^users",
 *                      "roles^agent22-upload-packages^users",
 *                      "roles^agent22-upgrade-agent^users",
 *                      "roles^agent22-read-built-packages^users",
 *                      "roles^agent22-build-packages^users",
 *                      "roles^agent22-restart-agent^users",
 *                      "roles^agent-restart-agent22^users"
 *                  ]
 *              }
 *          ]
 *      }
 *
 *  The lists of the file are added to the lists here (as a set: an item
 *  equal to one here is not repeated). Each command refuses the node it is
 *  not for (install-package and install-stored-package a node that builds
 *  from source; upgrade-agent,
 *  list-built-packages, read-built-package and build-package a node of
 *  packages, and the last three a development machine too), so the roles
 *  can be linked on every node. Link a user only once the agent that
 *  runs has these roles: a seed that names a role the store has not is an
 *  ERROR at every start.
 *
 *  The roles of a closed leaf of a deploy center (7.34.40+), for this
 *  agent with its gate of the commands on (`"yuno": {"enable_command_authz":
 *  true}` in the json file): `agent-deploy`, `agent-operate`, `agent-read`
 *  and `agent-test` name their commands in the scope of
 *  `__execute_command__`, for this agent and its `__yuno__` service, and
 *  `agent-deploy-store` and `agent-read-store`, their child roles, give the
 *  permissions of the treedb of this agent that the snaps ask.
 *  `agent-deploy` has `run-yuno` and `kill-yuno` too (7.42.3+): a yuno is
 *  stopped before it is deleted, and started again if that is refused.
 *  `agent-read-copies` (7.41.0+), also a child of agent-read, gives
 *  command-yuno for the two lists of the copies of the stores.
 *  `agent-read-log-summary` (7.44.4+), one more child of agent-read, gives
 *  it for the summary of the errors of the node (display-summary of the
 *  yuno logcenter). `agent-reset-log-counters` (7.44.4+) sets that summary
 *  to zero, and with it the log of the day: no other role has it, nor is it
 *  a child of one. `agent-deploy-configs` (7.45.0+), with its child
 *  `agent-deploy-configs-store`, creates realms, configurations and the
 *  records of yunos, and promotes them with its snaps; it installs no
 *  binary: for a node that takes only its configurations from a deploy
 *  center. It keeps the binaries of the node, and it is no barrier against
 *  who has it: a configuration chooses the services of a yuno, and C_PTY,
 *  which every yuno registers, runs a process. `agent-console` (7.45.0+),
 *  with its child `agent-console-agent22`, opens a console, which is a
 *  shell: who has it can do everything in the node, so no other role gives
 *  it and set-leaf does not link it. Nobody has these two until an
 *  administrator links them.
 *  With the gate off they grant what they name and change nothing else. What
 *  all of these but `agent-deploy-store` and `agent-read-store` grant
 *  (`permission`, `permissions`, `parameters`: the ones that the seed names)
 *  follows this binary (7.34.46+): the seeds never rewrite a
 *  role that the store has, so the agent writes these fields over the stored
 *  ones at each start when they differ (refresh_leaf_roles() of c_agent.c).
 *  A command added to one of them reaches every node with its next agent.
 *
 *  The file must write the key as here, `Authz.initial_load`. A service
 *  name matches a key in any case, so `authz.initial_load` reaches the same
 *  service, but it is another key of the json: it is not merged with this
 *  one, and the service takes the file's whole. Then these roles are not
 *  seeded (`--print-config` shows the two keys).
 */
PRIVATE char variable_config[]= "\
{                                                                   \n\
    '__json_config_variables__': {                                  \n\
        '__realm_id__': '/yuneta_agent.trdb',                       \n\
        '__input_url__': 'ws://127.0.0.1:1991',                     \n\
        '__input_secure_url__': 'wss://0.0.0.0:1993'                \n\
    },                                                              \n\
    'environment': {                                                \n\
        'realm_id': '(^^__realm_id__^^)',                           \n\
        'console_log_handlers': {                                   \n\
            'to_stdout': {                                          \n\
                'handler_type': 'stdout',                           \n\
                'handler_options': 255                              \n\
            },                                                      \n\
            'to_file': {                                            \n\
                'handler_type': 'file',                             \n\
                'handler_options': 255,                             \n\
                'max_megas_rotatoryfile_size': 600,                 \n\
                'filename_mask': 'yuneta_agent-W.log'               \n\
            },                                                      \n\
            'to_udp': {                                             \n\
                'handler_type': 'udp',                              \n\
                'url': 'udp://127.0.0.1:1992',                      \n\
                'handler_options': 255                              \n\
            }                                                       \n\
        },                                                          \n\
        'daemon_log_handlers': {                                    \n\
            'to_file': {                                            \n\
                'handler_type': 'file',                             \n\
                'handler_options': 255,                             \n\
                'max_megas_rotatoryfile_size': 600,                 \n\
                'filename_mask': 'yuneta_agent-W.log'               \n\
            },                                                      \n\
            'to_udp': {                                             \n\
                'handler_type': 'udp',                              \n\
                'url': 'udp://127.0.0.1:1992',                      \n\
                'handler_options': 255                              \n\
            }                                                       \n\
        }                                                           \n\
    },                                                              \n\
    'yuno': {                                                       \n\
        'yuno_name': '(^^__hostname__^^)',                          \n\
        'trace_levels': {                                           \n\
            'C_TCP': ['connections'],                               \n\
            'C_TCP_S': ['listen', 'not-accepted', 'accepted']       \n\
        }                                                           \n\
    },                                                              \n\
    'global': {                                                     \n\
        'controlcenter.__json_config_variables__': {               \n\
            '__output_url__': 'yunetacontrol.com:1988'                  \n\
        },                                                          \n\
        'Authz.master': true,                                       \n\
        'Authz.on_critical_error': 0,                               \n\
        'Authz.authz_service': 'agent',                             \n\
        'Authz.assertion_time_leeway': 86400,                       \n\
        'Authz.assertion_jwks': [                                   \n\
            {                                                       \n\
                'kid': 'controlcenter',                             \n\
                'kty': 'EC',                                        \n\
                'crv': 'P-256',                                     \n\
                'alg': 'ES256',                                     \n\
                'use': 'sig',                                       \n\
                'x': 'SspwtJ3T9WdgfLbM9tN3gfgVkViDJsy_024aFjU6sZY', \n\
                'y': 'ljmIEBKbbX9ZSbbfmUYqc2DfQhSyyYNhkykkDUY3MFM'  \n\
            }                                                       \n\
        ],                                                          \n\
        'Authz.max_sessions_per_user': 4,                           \n\
        'Authz.initial_load': {                                     \n\
            'roles': [                                              \n\
                {                                                   \n\
                    'id': 'root',                                   \n\
                    'disabled': false,                              \n\
                    'description': 'Super-Owner of system',         \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': '*',                                 \n\
                    'permission': '*'                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-deploy',                           \n\
                    'disabled': false,                              \n\
                    'description': 'with the gate on (a leaf): the commands that change the node, run-yuno and kill-yuno, and the reads that show configurations', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': '*',                                 \n\
                    'permission': '__execute_command__',            \n\
                    'parameters': {                                 \n\
                        'command': [                                \n\
                            'create-realm',                         \n\
                            'read-webserver-conf',                  \n\
                            'write-webserver-conf',                 \n\
                            'delete-webserver-conf',                \n\
                            'restore-webserver-conf',               \n\
                            'confirm-webserver-conf',               \n\
                            'issue-cert',                           \n\
                            'renew-certs',                          \n\
                            'delete-cert',                          \n\
                            'install-cert',                         \n\
                            'create-store-key',                     \n\
                            'rotate-store-key',                     \n\
                            'delete-store-key',                     \n\
                            'node-wrap-key',                        \n\
                            'export-store-key',                     \n\
                            'import-store-key',                     \n\
                            'add-key-holder',                       \n\
                            'delete-key-holder',                    \n\
                            'confirm-store-key-copy',               \n\
                            'set-certbot-account',                  \n\
                            'set-certbot-credentials',              \n\
                            'upload-gui',                           \n\
                            'rollback-gui',                         \n\
                            'delete-gui',                           \n\
                            'update-realm',                         \n\
                            'delete-realm',                         \n\
                            'install-binary',                       \n\
                            'update-binary',                        \n\
                            'delete-binary',                        \n\
                            'create-config',                        \n\
                            'edit-config',                          \n\
                            'update-config',                        \n\
                            'delete-config',                        \n\
                            'find-new-yunos',                       \n\
                            'create-yuno',                          \n\
                            'delete-yuno',                          \n\
                            'run-yuno',                             \n\
                            'kill-yuno',                            \n\
                            'set-tag',                              \n\
                            'set-multiple',                         \n\
                            'edit-yuno-config',                     \n\
                            'update-public-service',                \n\
                            'delete-public-service',                \n\
                            'shoot-snap',                           \n\
                            'activate-snap',                        \n\
                            'deactivate-snap',                      \n\
                            'confirm-restart',                      \n\
                            'remove-snap',                          \n\
                            'replicate-node',                       \n\
                            'upgrade-node',                         \n\
                            'replicate-binaries',                   \n\
                            'read-file',                            \n\
                            'read-binary-file',                     \n\
                            'read-json',                            \n\
                            'view-config',                          \n\
                            'view-yuno-config',                     \n\
                            'running-keys',                         \n\
                            'running-bin',                          \n\
                            'restart-agent22',                      \n\
                            'shutdown',                             \n\
                            'reload-certs',                         \n\
                            'add-allowed-ip',                       \n\
                            'remove-allowed-ip',                    \n\
                            'add-denied-ip',                        \n\
                            'remove-denied-ip',                     \n\
                            'add-log-handler',                      \n\
                            'delete-log-handler',                   \n\
                            'write-attr',                           \n\
                            'enable-gobj',                          \n\
                            'disable-gobj',                         \n\
                            'remove-persistent-attrs'               \n\
                        ]                                           \n\
                    }                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-operate',                          \n\
                    'disabled': false,                              \n\
                    'description': 'with the gate on (a leaf): run, kill, play, pause, enable, disable and trace the yunos, and command-yuno (with a role of the permission command-yuno too)', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': '*',                                 \n\
                    'permission': '__execute_command__',            \n\
                    'parameters': {                                 \n\
                        'command': [                                \n\
                            'run-yuno',                             \n\
                            'test-webserver',                       \n\
                            'reload-webserver',                     \n\
                            'kill-yuno',                            \n\
                            'play-yuno',                            \n\
                            'pause-yuno',                           \n\
                            'enable-yuno',                          \n\
                            'disable-yuno',                         \n\
                            'trace-on-yuno',                        \n\
                            'trace-off-yuno',                       \n\
                            'set-graceful-kill',                    \n\
                            'set-quick-kill',                       \n\
                            'cert-sync-now',                        \n\
                            'command-yuno',                         \n\
                            'set-global-trace',                     \n\
                            'set-global-no-trace',                  \n\
                            'set-gclass-trace',                     \n\
                            'set-gclass-no-trace',                  \n\
                            'set-gobj-trace',                       \n\
                            'set-gobj-no-trace',                    \n\
                            'set-trace-filter',                     \n\
                            'reset-all-traces',                     \n\
                            'set-deep-trace',                       \n\
                            'set-machine-format',                   \n\
                            'publish-stats',                        \n\
                            'reset-log-counters',                   \n\
                            'truncate-log-file'                     \n\
                        ]                                           \n\
                    }                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-read',                             \n\
                    'disabled': false,                              \n\
                    'description': 'with the gate on (a leaf): the commands that read the node, not its configurations', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': '*',                                 \n\
                    'permission': '__execute_command__',            \n\
                    'parameters': {                                 \n\
                        'command': [                                \n\
                            'help',                                 \n\
                            'authzs',                               \n\
                            'ping',                                 \n\
                            'can-execute',                          \n\
                            'node-uuid',                            \n\
                            'check-json',                           \n\
                            'cert-sync-status',                     \n\
                            'info-certs',                           \n\
                            'list-store-keys',                      \n\
                            'encryption-status',                    \n\
                            'list-key-holders',                     \n\
                            'list-held-keys',                       \n\
                            'list-stores',                          \n\
                            'webserver-status',                     \n\
                            'list-webserver-confs',                 \n\
                            'list-webserver-backups',               \n\
                            'list-certbot-certs',                   \n\
                            'certbot-status',                       \n\
                            'certs-job-status',                     \n\
                            'list-guis',                            \n\
                            'dir-yuneta',                           \n\
                            'dir-realms',                           \n\
                            'dir-repos',                            \n\
                            'dir-store',                            \n\
                            'dir-logs',                             \n\
                            'dir-local-data',                       \n\
                            'list-realms',                          \n\
                            'list-realms-instances',                \n\
                            'check-realm',                          \n\
                            'list-binaries',                        \n\
                            'list-binaries-instances',              \n\
                            'check-binaries',                       \n\
                            'check-binaries-status',                \n\
                            'list-configs',                         \n\
                            'list-configs-instances',               \n\
                            'top',                                  \n\
                            'list-yunos',                           \n\
                            'list-yunos-instances',                 \n\
                            'list-yunos-out-of-snap',               \n\
                            'check-yunos',                          \n\
                            'list-alerts',                          \n\
                            'stats-yuno',                           \n\
                            'watch-yuno-stats',                     \n\
                            'list-stats-history',                   \n\
                            'stats-history',                        \n\
                            'authzs-yuno',                          \n\
                            'list-public-services',                 \n\
                            'list-public-services-instances',       \n\
                            'list-listening-ports',                 \n\
                            'snaps',                                \n\
                            'snap-content',                         \n\
                            'info-cpus',                            \n\
                            'info-ifs',                             \n\
                            'info-os',                              \n\
                            'info-machine',                         \n\
                            'info-uptime',                          \n\
                            'info-inotify',                         \n\
                            'info-mem',                             \n\
                            'cert-expiry-status',                   \n\
                            'list-allowed-ips',                     \n\
                            'list-denied-ips',                      \n\
                            'system-schema',                        \n\
                            'global-variables',                     \n\
                            'view-log-counters',                    \n\
                            'list-log-handlers',                    \n\
                            'view-gclass-register',                 \n\
                            'services',                             \n\
                            'top-services',                         \n\
                            'view-attrs',                           \n\
                            'view-attrs-schema',                    \n\
                            'view-gclass',                          \n\
                            'view-gobj',                            \n\
                            'view-gobj-tree',                       \n\
                            'list-persistent-attrs',                \n\
                            'list-subscriptions',                   \n\
                            'list-subscribings',                    \n\
                            'list-gclass-commands',                 \n\
                            'list-gobj-commands',                   \n\
                            'info-global-trace',                    \n\
                            'info-gclass-trace',                    \n\
                            'get-global-trace',                     \n\
                            'get-global-no-trace',                  \n\
                            'get-gclass-trace',                     \n\
                            'get-gclass-no-trace',                  \n\
                            'get-gobj-trace',                       \n\
                            'get-gobj-no-trace',                    \n\
                            'get-trace-filter'                      \n\
                        ]                                           \n\
                    }                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-deploy-store',                     \n\
                    'disabled': false,                              \n\
                    'description': 'child of agent-deploy: create, update and delete in the treedb of the agent (shoot-snap, activate-snap, deactivate-snap, remove-snap)', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-deploy^roles',   \n\
                    'service': 'treedb_yuneta_agent',               \n\
                    'permissions': [                                \n\
                        {'permission': 'create'},                   \n\
                        {'permission': 'update'},                   \n\
                        {'permission': 'delete'}                    \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-read-store',                       \n\
                    'disabled': false,                              \n\
                    'description': 'child of agent-read: read the treedb of the agent (snaps, snap-content)', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-read^roles',     \n\
                    'service': 'treedb_yuneta_agent',               \n\
                    'permission': 'read'                            \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-read-copies',                      \n\
                    'disabled': false,                              \n\
                    'description': 'child of agent-read: the lists of the copies of the stores, of the yunos archive_keeper and archive_sender (list-copies, list-sources), with command-yuno',\n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-read^roles',     \n\
                    'service': 'agent',                             \n\
                    'permissions': [                                \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {'command': ['command-yuno']}\n\
                        },                                          \n\
                        {                                           \n\
                            'permission': 'command-yuno',           \n\
                            'parameters': {                         \n\
                                'command': ['list-copies', 'list-sources']\n\
                            }                                       \n\
                        }                                           \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-read-log-summary',                 \n\
                    'disabled': false,                              \n\
                    'description': 'child of agent-read: the summary of the errors of the node, of the yuno logcenter (display-summary), with command-yuno',\n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-read^roles',     \n\
                    'service': 'agent',                             \n\
                    'permissions': [                                \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {'command': ['command-yuno']}\n\
                        },                                          \n\
                        {                                           \n\
                            'permission': 'command-yuno',           \n\
                            'parameters': {                         \n\
                                'service': 'logcenter',             \n\
                                'command': ['display-summary']      \n\
                            }                                       \n\
                        }                                           \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-reset-log-counters',               \n\
                    'disabled': false,                              \n\
                    'description': 'set that summary and its counters to zero, and empty the log of the day (reset-counters of the yuno logcenter), with command-yuno',\n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent',                             \n\
                    'permissions': [                                \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {'command': ['command-yuno']}\n\
                        },                                          \n\
                        {                                           \n\
                            'permission': 'command-yuno',           \n\
                            'parameters': {                         \n\
                                'service': 'logcenter',             \n\
                                'command': ['reset-counters']       \n\
                            }                                       \n\
                        }                                           \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-test',                             \n\
                    'disabled': false,                              \n\
                    'description': 'with the gate on (a leaf): crash-yuno and the stores, for the tests, and their own permissions', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': '*',                                 \n\
                    'permissions': [                                \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {                         \n\
                                'command': [                        \n\
                                    'crash-yuno',                   \n\
                                    'check-store',                  \n\
                                    'check-store-status',           \n\
                                    'delete-store'                  \n\
                                ]                                   \n\
                            }                                       \n\
                        },                                          \n\
                        {'permission': 'crash-yuno'},               \n\
                        {'permission': 'check-store'},              \n\
                        {'permission': 'delete-store'}              \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-deploy-configs',                   \n\
                    'disabled': false,                              \n\
                    'description': 'Deploy realms and configurations, never a binary. A configuration can make a yuno run a command of the system, as the user of the agents', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent',                             \n\
                    'permission': '__execute_command__',            \n\
                    'parameters': {                                 \n\
                        'command': [                                \n\
                            'shoot-snap',                           \n\
                            'create-config',                        \n\
                            'create-realm',                         \n\
                            'create-yuno',                          \n\
                            'deactivate-snap'                       \n\
                        ]                                           \n\
                    }                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-deploy-configs-store',             \n\
                    'disabled': false,                              \n\
                    'description': 'What its snaps ask in the treedb of the agent', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-deploy-configs^roles', \n\
                    'service': 'treedb_yuneta_agent',               \n\
                    'permissions': [                                \n\
                        {'permission': 'create'},                   \n\
                        {'permission': 'update'},                   \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {                         \n\
                                'command': ['shoot-snap', 'deactivate-snap'] \n\
                            }                                       \n\
                        }                                           \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-console',                          \n\
                    'disabled': false,                              \n\
                    'description': 'open a console of the agent, type in it, list and close them. A console is a shell of the user of the agents: who has this role can do everything in the node', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent',                             \n\
                    'permissions': [                                \n\
                        {                                           \n\
                            'permission': '__execute_command__',    \n\
                            'parameters': {                         \n\
                                'command': [                        \n\
                                    'list-consoles',                \n\
                                    'open-console',                 \n\
                                    'close-console',                \n\
                                    'write-tty'                     \n\
                                ]                                   \n\
                            }                                       \n\
                        },                                          \n\
                        {'permission': 'list-consoles'},            \n\
                        {'permission': 'open-console'},             \n\
                        {'permission': 'close-console'}             \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-console-agent22',                  \n\
                    'disabled': false,                              \n\
                    'description': 'child of agent-console: the same in agent22', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': 'roles^agent-console^roles',  \n\
                    'service': 'agent22',                           \n\
                    'permissions': [                                \n\
                        {'permission': 'list-consoles'},            \n\
                        {'permission': 'open-console'},             \n\
                        {'permission': 'close-console'}             \n\
                    ]                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-set-leaf',                       \n\
                    'disabled': false,                              \n\
                    'description': 'set-leaf of agent22, nothing else: it closes or opens the gate of the main agent and links users, as root over the main agent', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'set-leaf'                        \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-install-package',                \n\
                    'disabled': false,                              \n\
                    'description': 'install-package of agent22, nothing else', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'install-package'                 \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-upload-packages',                \n\
                    'disabled': false,                              \n\
                    'description': 'upload-package and list-stored-packages of agent22, nothing else', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'upload-packages'                 \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-upgrade-agent',                  \n\
                    'disabled': false,                              \n\
                    'description': 'upgrade-agent of agent22, nothing else', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'upgrade-agent'                   \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-read-built-packages',            \n\
                    'disabled': false,                              \n\
                    'description': 'list-built-packages, read-built-package, list-built-yunos and read-built-yuno of agent22, nothing else', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'read-built-packages'             \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-build-packages',                 \n\
                    'disabled': false,                              \n\
                    'description': 'build-package, check-projects, build-projects, test-sdk and their status in agent22, nothing else: the tag built, never older than agent22, is the version of the node after its restart', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'build-packages'                  \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent22-restart-agent',                  \n\
                    'disabled': false,                              \n\
                    'description': 'restart-agent of agent22, nothing else: the main agent restarts with the binary on disk', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent22',                           \n\
                    'permission': 'restart-agent'                   \n\
                },                                                  \n\
                {                                                   \n\
                    'id': 'agent-restart-agent22',                  \n\
                    'disabled': false,                              \n\
                    'description': 'restart-agent22 of the agent, nothing else: agent22 restarts with the binary on disk', \n\
                    'realm_id': '*',                                \n\
                    'parent_role_id': '',                           \n\
                    'service': 'agent',                             \n\
                    'permission': 'restart-agent22'                 \n\
                }                                                   \n\
            ],                                                      \n\
            'users': [                                              \n\
                {                                                   \n\
                    'id': 'yuneta',                                 \n\
                    'roles': [                                      \n\
                        'roles^root^users'                          \n\
                    ]                                               \n\
                }                                                   \n\
            ]                                                       \n\
        }                                                           \n\
    },                                                              \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'authz',                                        \n\
            'gclass': 'C_AUTHZ',                                    \n\
            'priority': 0,                                          \n\
            'autostart': true,                                      \n\
            'autoplay': true                                        \n\
        },                                                          \n\
        {                                               \n\
            'name': 'agent',                            \n\
            'gclass': 'C_AGENT',                        \n\
            'default_service': true,                    \n\
            'autostart': true,                          \n\
            'autoplay': true,                           \n\
            'kw': {                                     \n\
            },                                          \n\
            'children': [                               \n\
            ]                                           \n\
        },                                              \n\
        {                                               \n\
            'name': '__input_side__',                   \n\
            'gclass': 'C_IOGATE',                       \n\
            'as_service': true,                         \n\
            'autostart': true,                          \n\
            'autoplay': false,                          \n\
            'kw': {                                     \n\
            },                                          \n\
            'children': [                                       \n\
                {                                               \n\
                    'name': 'agent_server_port',                \n\
                    'gclass': 'C_TCP_S',                        \n\
                    'as_service': true,                         \n\
                    'kw': {                                     \n\
                        'url': '(^^__input_url__^^)',           \n\
                        'exitOnError': 0,                       \n\
                        'child_tree_filter': {                      \n\
                            'kw': {                                 \n\
                                '__gclass_name__': 'C_CHANNEL',     \n\
                                '__disabled__': false,              \n\
                                'connected': false                  \n\
                            }                                       \n\
                        }                                           \n\
                    }                                               \n\
                },                                                  \n\
                {                                                   \n\
                    'name': 'agent_secure_port',                    \n\
                    'gclass': 'C_TCP_S',                            \n\
                    'as_service': true,                             \n\
                    'kw': {                                         \n\
                        'crypto': {                                 \n\
                            'library': '" TLS_LIBRARY_NAME "',      \n\
    'ssl_certificate': '/yuneta/agent/certs/yuneta_agent.crt',      \n\
    'ssl_certificate_key': '/yuneta/agent/certs/yuneta_agent.key',  \n\
                            'trace': false                          \n\
                        },                                          \n\
                        'url': '(^^__input_secure_url__^^)',        \n\
                        'exitOnError': 0,                           \n\
                        'child_tree_filter': {                      \n\
                            'kw': {                                 \n\
                                '__gclass_name__': 'C_CHANNEL',     \n\
                                '__disabled__': false,              \n\
                                'connected': false                  \n\
                            }                                       \n\
                        }                                           \n\
                    }                                               \n\
                }                                                   \n\
            ],                                                  \n\
            '[^^children^^]': {                                 \n\
                '__range__': [0,300], #^^ max 300 users         \n\
                '__vars__': {                                   \n\
                },                                              \n\
                '__content__': {                                \n\
                    'name': 'input-(^^__range__^^)',                \n\
                    'gclass': 'C_CHANNEL',                          \n\
                    'kw': {                                         \n\
                    },                                              \n\
                    'children': [                                     \n\
                        {                                               \n\
                            'name': 'input-(^^__range__^^)',            \n\
                            'gclass': 'C_IEVENT_SRV',                   \n\
                            'kw': {                                     \n\
                            },                                          \n\
                            'children': [                               \n\
                                {                                       \n\
                                    'name': 'input-(^^__range__^^)',    \n\
                                    'gclass': 'C_WEBSOCKET',            \n\
                                    'kw': {                             \n\
                                        'iamServer': true,              \n\
                                        'timeout_handshake': 5000       \n\
                                    },                                  \n\
                                    'children': [                               \n\
                                        {                                       \n\
                                            'name': 'input-(^^__range__^^)',    \n\
                                            'gclass': 'C_TCP',                  \n\
                                            'kw': {                             \n\
                                                'timeout_tls_handshake': 5000   \n\
                                            }                                   \n\
                                        }                                       \n\
                                    ]                                           \n\
                                }                               \n\
                            ]                                   \n\
                        }                                       \n\
                    ]                                           \n\
                }                                               \n\
            }                                                   \n\
        },                                              \n\
        {                                               \n\
            'name': 'controlcenter',                    \n\
            'gclass': 'C_IEVENT_CLI',                   \n\
            'autostart': false,                         \n\
            'autoplay': false,                          \n\
            'kw': {                                     \n\
                'remote_yuno_name': '',                 \n\
                'remote_yuno_role': 'controlcenter',    \n\
                'remote_yuno_service': 'controlcenter', \n\
                'verify_operator': true,                \n\
                'service_principal': 'controlcenter'    \n\
            },                                          \n\
            'children': [                                \n\
                {                                               \n\
                    'name': 'controlcenter_cli',                \n\
                    'gclass': 'C_IOGATE',                       \n\
                    'as_service': true,                         \n\
                    'kw': {                                     \n\
                    },                                          \n\
                    'children': [                               \n\
                        {                                               \n\
                            'name': 'controlcenter_cli',                \n\
                            'gclass': 'C_CHANNEL',                      \n\
                            'kw': {                                     \n\
                            },                                          \n\
                            'children': [                               \n\
                                {                                       \n\
                                    'name': 'controlcenter_cli',        \n\
                                    'gclass': 'C_PROT_TCP4H',           \n\
                                    'children': [                               \n\
                                        {                                       \n\
                                            'name': 'controlcenter_cli',        \n\
                                            'gclass': 'C_TCP',                  \n\
                                            'kw': {                             \n\
                                                'timeout_between_connections': 10000, \n\
                                                'crypto': {                     \n\
                                                    'library': '" TLS_LIBRARY_NAME "', \n\
'ssl_trusted_certificate': '/yuneta/agent/certs/controlcenter.crt',              \n\
'ssl_certificate': '/yuneta/agent/certs/yuneta_agent.crt',                      \n\
'ssl_certificate_key': '/yuneta/agent/certs/yuneta_agent.key',                  \n\
                                                    'ssl_server_name': 'yuneta_agent.yuneta.io', \n\
                                                    'trace': false              \n\
                                                },                              \n\
'url': 'tcps://(^^__sys_machine__^^).(^^__node_owner__^^).(^^__output_url__^^)' \n\
                                            }                                   \n\
                                        }                                       \n\
                                    ]                                           \n\
                                }                                       \n\
                            ]                                           \n\
                        }                                               \n\
                    ]                                   \n\
                }                                       \n\
            ]                                           \n\
        }                                              \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************************
 *                      Register
 ***************************************************************************/
static int register_yuno_and_more(void)
{
    int result = 0;

    /*--------------------*
     *  Register gclass
     *--------------------*/
    result += register_c_agent();

    /*------------------------------------------------*
     *          Traces
     *------------------------------------------------*/
    // Avoid timer trace, too much information
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER0), "machine", TRUE);
    gobj_set_gclass_no_trace(gclass_find_by_name(C_TIMER), "machine", TRUE);
    gobj_set_global_no_trace("timer_periodic", TRUE);

    gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_SRV), "identity-card", TRUE);
    gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_CLI), "identity-card", TRUE);

    // gobj_set_gclass_trace(gclass_find_by_name(C_COUNTER), "debug", TRUE);

    // Samples of traces
    // gobj_set_gclass_trace(gclass_find_by_name(C_TCP), "traffic", TRUE);

    // Global traces
    // gobj_set_global_trace("create_delete", TRUE);
    // gobj_set_global_trace("machine", TRUE);
    // gobj_set_global_trace("create_delete2", TRUE);
    // gobj_set_global_trace("subscriptions", TRUE);
    // gobj_set_global_trace("start_stop", TRUE);
    // gobj_set_global_trace("monitor", TRUE);
    // gobj_set_global_trace("event_monitor", TRUE);
    // gobj_set_global_trace("liburing", TRUE);
    // gobj_set_global_trace("ev_kw", TRUE);
    // gobj_set_global_trace("authzs", TRUE);
    // gobj_set_global_trace("states", TRUE);
    // gobj_set_global_trace("gbuffers", TRUE);
    // gobj_set_global_trace("timer_periodic", TRUE);
    // gobj_set_global_trace("timer", TRUE);
    // gobj_set_global_trace("liburing_timer", TRUE);

    return result;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*------------------------------------------------*
     *      To check memory loss
     *------------------------------------------------*/
    unsigned long memory_check_list[] = {0, 0}; // WARNING: the list ended with 0
    set_memory_check_list(memory_check_list);

    /*------------------------------------------------*
     *      To check
     *------------------------------------------------*/
    // gobj_set_deep_tracing(1);
    // set_auto_kill_time(6);
    // set_measure_times(-1 & ~YEV_TIMER_TYPE);

    /*------------------------------------------------*
     *          Start yuneta
     *------------------------------------------------*/
    helper_quote2doublequote(fixed_config);
    helper_quote2doublequote(variable_config);
    yuneta_setup(
        NULL,       // persistent_attrs, default internal dbsimple
        NULL,       // command_parser, default internal command_parser
        NULL,       // stats_parser, default internal stats_parser
        NULL,       // authz_checker, default Monoclass C_AUTHZ
        NULL,       // authentication_parser, default Monoclass C_AUTHZ
        MEM_MAX_BLOCK,
        MEM_MAX_SYSTEM_MEMORY
    );
    return yuneta_entry_point(
        argc, argv,
        APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
        fixed_config,
        variable_config,
        register_yuno_and_more,
        NULL
    );
}
