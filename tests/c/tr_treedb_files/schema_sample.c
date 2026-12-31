#pragma once

/*
 *  Two host topics with 'file' columns, and nothing else: __assets__ and
 *  its hooks are treedb's own business, derived at open.
 *    - items: 'image' and 'label_code' are files (two files in one record);
 *      'updated' and 'seen' are `now` columns with no `writable`, as the
 *      "Update Time" of the projects -- 'seen' volatile (not persistent)
 *    - sites: 'map' is a file narrowed to pdf, 4 KB, by its column
 */
static char schema_sample[]= "\
{                                                                   \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'items',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'name': {                                           \n\
                    'header': 'Name',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','writable']               \n\
                },                                                  \n\
                'image': {                                          \n\
                    'header': 'Image',                              \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey','file','writable']              \n\
                },                                                  \n\
                'label_code': {                                     \n\
                    'header': 'Label code',                         \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey','file','writable']              \n\
                },                                                  \n\
                'updated': {                                        \n\
                    'header': 'Update Time',                        \n\
                    'fillspace': 20,                                \n\
                    'type': 'integer',                              \n\
                    'flag': ['persistent','time','now']             \n\
                },                                                  \n\
                'seen': {                                           \n\
                    'header': 'Seen',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'integer',                              \n\
                    'flag': ['time','now']                          \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'topic_name': 'sites',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'map': {                                            \n\
                    'header': 'Map',                                \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey','file'],                        \n\
                    'properties': {                                 \n\
                        'content_types': ['application/pdf'],       \n\
                        'max_size': 4096                            \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/*
 *  A SECOND treedb on the same tranger: __assets__ is the tranger's, so the
 *  two share the topic and the blobs, each with its own copy of the nodes.
 */
static char schema_sample2[] __attribute__((unused)) = "\
{                                                                   \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'tickets',                                \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'scan': {                                           \n\
                    'header': 'Scan',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey','file','writable']              \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
