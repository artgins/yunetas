# End-to-End Encrypted Values

A column of a treedb with the flag `e2e` holds a value that only its end user
reads. The client encrypts the value, and the server stores the text and has no
key. These functions make the keys, and encrypt and decrypt the values. They are
in gobj-js 7.36.0 and later, and the flag is in SDK 7.36.0 and later.

The column, in the schema of the treedb:

```c
    'secret': {                                     \n\
        'header': 'Private note',                   \n\
        'type': 'string',                           \n\
        'flag': ['persistent', 'writable', 'e2e']   \n\
    }                                               \n\
```

CAUTION: a lost passphrase is lost data. Nobody can recover it, not even the
administrator of the server.

CAUTION: the web server that gives the page to the browser can change its
JavaScript, and a changed page can take the passphrase. No function of this
module can prevent it.

The functions need WebCrypto. In a browser, that is a page of `https` or of
`localhost`. In Node, it is version 22 or later. Each function that fails throws
an `Error`, or rejects with one, and its message starts with `e2e:`.

## Example

```javascript
import {
    e2e_create_key,
    e2e_open_key,
    e2e_encrypt,
    e2e_decrypt,
} from "@yuneta/gobj-js";

// The first time: make the key, and store `descriptor` in the node of the user
const {descriptor, key} = await e2e_create_key("correct horse battery staple");

// Write a value: the text to store in the `e2e` column
const value = await e2e_encrypt(key, "my private note", "notes^n1^secret");
//  "e2e:1:<key id>:<nonce>:<ciphertext>"

// Another day, on another device: open the key with the passphrase
const same_key = await e2e_open_key(descriptor, "correct horse battery staple");
const text = await e2e_decrypt(same_key, value, "notes^n1^secret");
//  "my private note"
```

Keep a key only in memory. Never put it in a `kw`, nor in the storage of the
browser. A `kw` is written to the traces.

## The key of a user

A data key is random, and it encrypts the values. The passphrase encrypts the
data key. The descriptor holds the data key encrypted, so you can store it on
the server.

(js_e2e_create_key)=
### [`e2e_create_key(passphrase, options)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L742)

Makes the key of a user. It returns a promise of `{descriptor, key}`.
`descriptor` is plain JSON with no secret in clear. `key` is what
[`e2e_encrypt()`](#js_e2e_encrypt) and [`e2e_decrypt()`](#js_e2e_decrypt) take.

It rejects a passphrase of fewer than
[`E2E_MIN_PASSPHRASE_LENGTH`](#js_E2E_MIN_PASSPHRASE_LENGTH) characters.

`options` sets the cost of the passphrase, `{memory_kib, passes}`. The default
is 65536 (64 MiB) and 3. The memory goes from 19456 to 262144, and the passes go
from 2 to 10. With the default a passphrase takes some 0.5 seconds in a computer,
and 2 to 3 seconds in a slow phone.

```javascript
const {descriptor, key} = await e2e_create_key(passphrase, {memory_kib: 19456, passes: 2});
```

(js_e2e_open_key)=
### [`e2e_open_key(descriptor, passphrase)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L766)

Opens the key of a descriptor with its passphrase. It returns a promise of the
key. With another passphrase it rejects with `e2e: wrong passphrase`.

```javascript
try {
    priv.key = await e2e_open_key(node.descriptor, passphrase);
} catch(e) {
    log_warning(e.message);     // "e2e: wrong passphrase"
}
```

(js_e2e_change_passphrase)=
### [`e2e_change_passphrase(descriptor, passphrase, new_passphrase, options)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L798)

Makes a new descriptor of the same data key, with another passphrase. No value
is encrypted again. Store the new descriptor in the place of the old one. To have
a recovery passphrase, keep the two.

```javascript
const new_descriptor = await e2e_change_passphrase(descriptor, old_one, new_one);
```

CAUTION: it does not lock out a person who knows the old passphrase. The data key
is the same, and the backups of the server keep the old descriptor. If a
passphrase leaked, make a new key with `e2e_create_key()`, and encrypt every
value again with it.

(js_e2e_is_key_descriptor)=
### [`e2e_is_key_descriptor(descriptor)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L708)

Says whether a JSON has the shape of a descriptor. It tries no passphrase.

```javascript
const has_key = e2e_is_key_descriptor(node.descriptor);    // false: make the key
```

(js_E2E_MIN_PASSPHRASE_LENGTH)=
### [`E2E_MIN_PASSPHRASE_LENGTH`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L163)

The number of characters that a new passphrase must have, 12. A person who has
the descriptor can try passphrases with no server in the middle, so a short one
is not safe.

```javascript
if(passphrase.length < E2E_MIN_PASSPHRASE_LENGTH) {
    show_error("the passphrase is too short");
}
```

## The values

(js_e2e_encrypt)=
### [`e2e_encrypt(key, text, context)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L826)

Encrypts a text. It returns a promise of the value to store. An empty text gives
`""`.

`context` names the place of the value, usually `"<topic>^<id>^<column>"`. It is
not stored, and it is required. If the server moves a value to another place, the
value does not decrypt there.

```javascript
const value = await e2e_encrypt(key, JSON.stringify({pin: "4821"}), "cards^c7^secret");
```

(js_e2e_decrypt)=
### [`e2e_decrypt(key, value, context)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L869)

Decrypts a value. It returns a promise of the text. `""` gives `""`. It rejects
in these cases:

| Message | Cause |
|---|---|
| `e2e: not an encrypted value` | The text is not a value of `e2e_encrypt()`. |
| `e2e: the value is of another key` | The value names another key. |
| `e2e: the value does not decrypt` | The context is another one, or the bytes changed. |

```javascript
const card = JSON.parse(await e2e_decrypt(key, node.secret, "cards^c7^secret"));
```

A value that decrypts can be an old one, because the server can give back a value
that it had before. The server can also empty a value. If your application must
know, encrypt a JSON that has a counter, and never an empty text.

(js_e2e_is_value)=
### [`e2e_is_value(value)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L691)

Says whether a text has the shape of an encrypted value. It needs no key.

```javascript
e2e_is_value("hello");      // false
```

(js_e2e_value_key_id)=
### [`e2e_value_key_id(value)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L699)

Gives the id of the key that a value names, or `null` when it is not a value. Use
it to find the values that an old key encrypted.

```javascript
const is_old = e2e_value_key_id(node.secret) !== descriptor.key_id;
```

## A value that several users read

A shared key encrypts the value, and each user gets the shared key encrypted for
its public key. The key of a user is never given to another user. The wrap uses
X25519 and ML-KEM-768 together, so it also resists a quantum computer.

```javascript
// Bob, one time: the server stores public_key and private_key in his node
const bob = await e2e_create_identity(bob_key);

// Alice: a shared key, a value, and the shared key encrypted for Bob
const shared = await e2e_create_shared_key();
const value = await e2e_encrypt(shared, "for the two of us", "docs^d1^body");
const wrap = await e2e_share_key(shared, bob.public_key, {fingerprint: fingerprint_that_bob_said});

// Bob: open the shared key, and read the value
const shared_of_bob = await e2e_open_shared_key(wrap, bob.identity);
const text = await e2e_decrypt(shared_of_bob, value, "docs^d1^body");
```

CAUTION: the server carries the public keys and the wraps, so it can change them.
The users must compare the two fingerprints by a channel that is not the server,
for example by telephone.

(js_e2e_create_identity)=
### [`e2e_create_identity(key)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L927)

Makes the pair of keys that the other users share with. It returns a promise of
`{public_key, private_key, identity}`. Store `public_key` and `private_key` in the
node of the user. `private_key` is encrypted with the key of the user. Keep
`identity` only in memory.

```javascript
const {public_key, private_key, identity} = await e2e_create_identity(key);
```

(js_e2e_open_identity)=
### [`e2e_open_identity(key, public_key, private_key)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L967)

Opens the identity of a user with its key. It returns a promise of the identity.
It rejects if `private_key` is not the one of `public_key`. So a server that
changed the public key is found here.

```javascript
const identity = await e2e_open_identity(key, node.public_key, node.private_key);
```

(js_e2e_is_public_key)=
### [`e2e_is_public_key(public_key)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L906)

Says whether a JSON has the shape of a public key.

```javascript
const can_receive = e2e_is_public_key(node.public_key);
```

(js_e2e_public_key_fingerprint)=
### [`e2e_public_key_fingerprint(public_key)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L1014)

Gives a promise of the fingerprint of a public key, eight groups of four
hexadecimal digits. Its user reads it to the user who shares.

```javascript
const fp = await e2e_public_key_fingerprint(public_key);
//  "3f9a 02c4 7e1b 55d0 9a6c e2f1 0b48 d7a3"
```

(js_e2e_create_shared_key)=
### [`e2e_create_shared_key()`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L1063)

Makes a key that can be given to other users. It returns a promise of the key,
and `e2e_encrypt()` and `e2e_decrypt()` take it. The key is never stored, so give
it also to yourself with `e2e_share_key()`.

```javascript
const shared = await e2e_create_shared_key();
const my_wrap = await e2e_share_key(shared, my_public_key);
```

(js_e2e_share_key)=
### [`e2e_share_key(shared_key, recipient_public_key, options)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L1097)

Encrypts a shared key for the public key of a user. It returns a promise of the
wrap, plain JSON that you can store on the server. Only that user opens it.

`options.fingerprint` is the fingerprint that the user told you. If the public key
has another one, the function rejects with
`e2e: the public key is not the one of the fingerprint`.

```javascript
const wrap = await e2e_share_key(shared, bob_public_key, {
    fingerprint: "3f9a 02c4 7e1b 55d0 9a6c e2f1 0b48 d7a3"
});
```

(js_e2e_open_shared_key)=
### [`e2e_open_shared_key(wrap, identity)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L1168)

Opens a shared key that was encrypted for this user. It returns a promise of the
key. If the wrap is for another user, it rejects with
`e2e: the shared key is not for this user`.

```javascript
const shared = await e2e_open_shared_key(wrap, identity);
```

(js_e2e_shared_key_fingerprint)=
### [`e2e_shared_key_fingerprint(shared_key)`](https://github.com/artgins/gobj-js/blob/7.36.0/src/e2e.js#L1038)

Gives a promise of the fingerprint of a shared key. The users that have the key
compare it. If the fingerprints are different, the server gave one of them another
key.

```javascript
const fp = await e2e_shared_key_fingerprint(shared);
```

## See also

- The README of [gobj-js](https://github.com/artgins/gobj-js), *End-to-end
  encrypted values*: what the context must have, and the steps for a passphrase
  that leaked.
- `kernel/c/timeranger2/DESIGN-encryption-at-rest.md` §16: the three levels of
  encryption, and what each one protects.
