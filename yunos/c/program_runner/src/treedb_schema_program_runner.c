/*
    Generated from the literal below by schema_to_diagram() (gobj-ui).
    This file holds this comment and the literal, nothing else: replace
    it whole with an export of the schema editor.

    treedb_program_runner  (schema_version 1)

    {}  dict hook   (N unique children)
    []  list hook   (n not-unique children)
    ()  string hook (1 unique child)
    (↖) 1 fkey      (1 parent)
    [↖] n fkeys     (n parents)
    {↖} N fkeys     (N parents)

    (2) pkey2 - secondary key
    (t) tkey  - time key
    *   field required
    =   field inherited


                        tools
            ┌───────────────────────────┐
            │* id                       │
            │  tool_version             │
            │  description              │
            │               archive (↖) │
            │  installed_by             │
            │  installed_at             │
            └───────────────────────────┘
*/

static char treedb_schema_program_runner[]= "\
{                                                                   \n\
    'id': 'treedb_program_runner',                                  \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'tools',                                          \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Tool',                               \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'required'                                  \n\
                    ]                                               \n\
                },                                                  \n\
                'tool_version': {                                   \n\
                    'header': 'Version',                            \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'writable',                                 \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'description': {                                    \n\
                    'header': 'Description',                        \n\
                    'type': 'string',                               \n\
                    'fillspace': 20,                                \n\
                    'flag': [                                       \n\
                        'writable',                                 \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'archive': {                                        \n\
                    'header': 'Archive',                            \n\
                    'type': 'string',                               \n\
                    'fillspace': 20,                                \n\
                    'flag': [                                       \n\
                        'fkey',                                     \n\
                        'file',                                     \n\
                        'writable'                                  \n\
                    ],                                              \n\
                    'properties': {                                 \n\
                        'content_types': [                          \n\
                            'application/gzip',                     \n\
                            'application/x-gzip',                   \n\
                            'application/x-xz'                      \n\
                        ]                                           \n\
                    }                                               \n\
                },                                                  \n\
                'installed_by': {                                   \n\
                    'header': 'Installed by',                       \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'installed_at': {                                   \n\
                    'header': 'Installed at',                       \n\
                    'type': 'integer',                              \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'time',                                     \n\
                        'now'                                       \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
