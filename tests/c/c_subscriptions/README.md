# c_subscriptions test

Tests subscribe / unsubscribe / publish semantics of the GObj framework. Verifies that events reach every subscriber and that unsubscribes (explicit and automatic on `gobj_destroy`) clean up properly.

- `test1`, `test2`: subscribe, publish and unsubscribe on a timer, with and
  without a `__filter__`. A repeated subscription is overridden.
- `test3`: the HARD subscriptions (`__hard_subscription__` in `__config__`).
  A repeated hard subscription is one: the second `gobj_subscribe_event()`
  logs a warning and returns the one there, and so does a plain subscription
  that matches it. Each event arrives once (up to 7.25.4 a second one was
  made with no log, and each event arrived twice).
  `gobj_unsubscribe_event()` leaves a hard subscription and logs a warning.
  `gobj_unsubscribe_list()` with `force` removes it. A plain subscription
  repeated is still overridden, and a hard one over a plain one replaces it.
  A repeated `__own_event__` subscription, and a repeated
  `__rename_event_name__` one with a `__global__`, are overridden too (one
  subscription, each event once), and `gobj_unsubscribe_event()` with the
  same kw removes them (up to 7.25.4 each repeat was a second subscription,
  and the withdrawal found nothing).
  A renamed subscription over a plain one, and two renames of one event,
  are two subscriptions (each event arrives once under each name), and each
  kw withdraws only its own. A renamed `__own_event__` subscription repeated
  is one (7.25.5 found the plain one, or the other rename, as a repeat of
  the renamed kw and replaced it).
  `gobj_unsubscribe_list()` removes the subscription it is given: with a
  plain and a filtered subscription coexisting, a stale plain one (already
  removed) removes nothing and is logged as a warning, and removing the live plain one
  leaves the filtered one in both lists (up to 7.25.20 the first entry
  whose fields matched was removed). A top-level `renamed_event` in the kw
  of `gobj_find_subscriptions()` filters nothing.
  In the other order a plain kw is a wildcard: a plain subscription over a
  renamed one replaces it, and a plain unsubscribe removes both. A
  subscription withdrawn by the `mt_subscription_deleted()` of an entry
  before it in the same unsubscribe is gone as asked, with no warning (it
  is not taken for a hard subscription kept). A subscription the
  publisher refuses (`mt_subscription_added()` answers -1) is not made and
  leaks nothing (up to 7.25.20 each refusal leaked it). A stale list that
  outlives its publisher (destroyed, its memory poisoned by
  `../emailsender/poison_alloc.c`) removes nothing and follows no pointer
  (up to 7.25.20 it read the freed publisher: a crash under the poison).
- `test4`: the records of the subscriptions (what a publication reads of
  each one, read when it is made, 7.28.0). A publication to 40 subscribers
  (more than the 32 records kept on the stack) reaches each one once. A
  subscriber that, in its action, unsubscribes a later one and subscribes a
  new one: in that publication neither gets the event. In the next one the
  new one does. `EV_STATE_CHANGED`, published only when somebody can see
  it: a subscriber that declares it gets every change, and one with a
  `__filter__` the changes the filter matches. The two lists of a
  subscription (the publisher's and the subscriber's): a subscription and
  its withdrawal look for the ones of the pair in the shorter of the two,
  and for the one to remove from both ends of a list. With 40 subscribers:
  they get an event in the order they subscribed, with the first, the last
  and one of the middle withdrawn and subscribed again; a repeat replaces
  the subscription of its own pair and no other; a plain kw withdraws the
  two subscriptions of its pair (a plain one and one with a `__filter__`)
  and no other; and the same with the lists the other way round (a
  publisher with one subscription whose subscriber holds 41). Up to 7.33.0
  the list walked was always the publisher's; the case is green with both.

## Run

```bash
ctest -R '^c_subscriptions/' --output-on-failure --test-dir build
```
