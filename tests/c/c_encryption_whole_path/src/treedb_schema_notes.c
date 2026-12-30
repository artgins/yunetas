/*
    Generated from the literal below by schema_to_diagram() (gobj-ui).
    This file holds this comment and the literal, nothing else: replace
    it whole with an export of the schema editor.

    treedb_notes  (schema_version 1)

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


                        users
            ┌───────────────────────────┐
            │* id                       │
            │  e2e_key                  │
            └───────────────────────────┘

                        notes
            ┌───────────────────────────┐
            │* id                       │
            │  title                    │
            │  secret                   │
            └───────────────────────────┘
*/

static char treedb_schema_notes[]= "\
{                                                                   \n\
    'id': 'treedb_notes',                                           \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'users',                                          \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'User',                               \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'required'                                  \n\
                    ]                                               \n\
                },                                                  \n\
                'e2e_key': {                                        \n\
                    'header': 'Key descriptor',                     \n\
                    'type': 'dict',                                 \n\
                    'fillspace': 10,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'writable'                                  \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'notes',                                          \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Note',                               \n\
                    'type': 'string',                               \n\
                    'fillspace': 10,                                \n\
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
                        'persistent',                               \n\
                        'writable'                                  \n\
                    ]                                               \n\
                },                                                  \n\
                'secret': {                                         \n\
                    'header': 'Private text',                       \n\
                    'type': 'string',                               \n\
                    'fillspace': 30,                                \n\
                    'flag': [                                       \n\
                        'persistent',                               \n\
                        'writable',                                 \n\
                        'e2e'                                       \n\
                    ]                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
