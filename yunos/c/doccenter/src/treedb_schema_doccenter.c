/*
    Generated from the literal below by schema_to_diagram() (gobj-ui).
    This file holds this comment and the literal, nothing else: replace
    it whole with an export of the schema editor.

    treedb_doccenter  (schema_version 1)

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


                       sources
            ┌───────────────────────────┐
            │* id                       │
            │  origin                   │
            │  commit                   │
            │  changed_at               │
            │              documents {} │ ◀─┐
            │  _geometry                │   │
            └───────────────────────────┘   │
                                            │
                      documents             │
            ┌───────────────────────────┐   │
            │* id                       │   │
            │                source (↖) │ ──┘
            │* path                     │
            │  title                    │
            │  size                     │
            │  digest                   │
            │  changed_at               │
            │  content                  │
            │  _geometry                │
            └───────────────────────────┘
*/

static char treedb_schema_doccenter[]= "\
{                                                                   \n\
    'id': 'treedb_doccenter',                                       \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'sources',                                        \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Source',                             \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'required'                                  \n\
                    ]                                               \n\
                },                                                  \n\
                'origin': {                                         \n\
                    'header': 'Origin',                             \n\
                    'type': 'string',                               \n\
                    'fillspace': 20,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'commit': {                                         \n\
                    'header': 'Commit',                             \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'changed_at': {                                     \n\
                    'header': 'Changed At',                         \n\
                    'type': 'integer',                              \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'time',                                     \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'documents': {                                      \n\
                    'header': 'Documents',                          \n\
                    'type': 'object',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'hook'                                      \n\
                    ],                                              \n\
                    'hook': {                                       \n\
                        'documents': 'source'                       \n\
                    }                                               \n\
                },                                                  \n\
                '_geometry': {                                      \n\
                    'header': 'Geometry',                           \n\
                    'type': 'blob',                                 \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'documents',                                      \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'fillspace': 5,                                 \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'required',                                 \n\
                        'rowid'                                     \n\
                    ]                                               \n\
                },                                                  \n\
                'source': {                                         \n\
                    'header': 'Source',                             \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'fkey'                                      \n\
                    ]                                               \n\
                },                                                  \n\
                'path': {                                           \n\
                    'header': 'Path',                               \n\
                    'type': 'string',                               \n\
                    'fillspace': 20,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'required'                                  \n\
                    ]                                               \n\
                },                                                  \n\
                'title': {                                          \n\
                    'header': 'Title',                              \n\
                    'type': 'string',                               \n\
                    'fillspace': 20,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'size': {                                           \n\
                    'header': 'Size',                               \n\
                    'type': 'integer',                              \n\
                    'fillspace': 5,                                 \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'digest': {                                         \n\
                    'header': 'Digest',                             \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'changed_at': {                                     \n\
                    'header': 'Changed At',                         \n\
                    'type': 'integer',                              \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'time',                                     \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                'content': {                                        \n\
                    'header': 'Content',                            \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                },                                                  \n\
                '_geometry': {                                      \n\
                    'header': 'Geometry',                           \n\
                    'type': 'blob',                                 \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent'                                \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
