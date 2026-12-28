# Macha: reading what a CONTROL claim did not take

For Macha's session, when it opens. By reading only (28 December 2026): Macha at `d712e340`, Dagda's
0.9.0 line at `5aea2ab4`. Nothing was compiled or run, and Macha was not touched.

## The fault

Asked to claim CONTROL objects, Dagda 0.5.0, 0.5.1, 0.6.1, 0.7.0 and 0.8.6 drop each one this node lacks and
cannot fetch, and still answer `held_here = true`, even when every object was dropped. `unheld` is
filled for DATA alone. So on those versions a caller cannot see the loss, and no change in Macha helps
before it is on 0.9.0.

On 0.9.0 the same call's evidence says, for CONTROL:

- `finished`: the claim ran to its end before the deadline. If false, `why` says what stopped it.
- `unheld`: the objects, sorted, not claimed, since this node lacks them and could not fetch them. It
  does not say that nobody holds them: a holder may be away.
- `held_here`: the rest are claimed here. False when there is no rest.

## How far Macha is exposed

Less than the call alone suggests. Before it claims, Macha's barrier reads the namespace nodes and
extent nodes it lists, the catalogue manifest and the changed shards, fetching what is not here, and
throws when one cannot be had. An ordinary commit's tombstone batch is written here just before. What
gets past is:

- an object lost between that read or write and the claim;
- in a merge, a tombstone batch only the other head named: it is listed as new, and never read.

## The change

**The call:** `NodeServices::retain_metadata_publication` (`src/service/node_services.cpp:594-603`),
the `claims().retain(RetentionClass::control, ..., Scope::here)`. It keeps `.held_here` alone today.
Keep the whole evidence, and decide in this order:

1. **`finished` is false:** do not publish. Throw `MetadataNotReady` with `why`. The claim may still
   land; claiming again is harmless.
2. **`unheld` names an object this commit brings in** (neither the parent nor, in a merge, any merge
   parent named it): do not publish. Throw `MetadataNotReady` naming those objects. Do not take them
   out of the commit and go on, and do not retry without end: the object must be put again or its
   holder return.
3. **`unheld` names only objects a parent already named:** publish. Log them at WARN, with their ids and
   the count. Their holder may be away, and a commit must not fail for that.
4. **`held_here` is false and `unheld` is shorter than `control`:** the claim itself failed. Throw as
   today. When `unheld` is all of `control`, false only means there was no rest; rules 2 and 3 decide.

**Telling 2 from 3.** `control` does not carry the difference today, and it can hold objects a parent
already named: `collect_namespace_tree_changes` collects more than what is new, on purpose, and a merge
lists the other head's batches. Keep a set of what the commit brings in beside `control`, as `introduced`
and `carried` do for DATA. When an object's side is not known, treat it as carried, and log it.

**DATA, the same barrier (`:585-589`):** the refusal is right but names nothing. Put `evidence.unheld`
in its text.

**No change:** `retain_on_peers` (`:609`) may go on ignoring both answers. It runs after the commit is
accepted, and what falls short is owed and repaired.

## Tests, red first

- A new CONTROL object removed between its put and the claim: the commit is refused, names the object,
  and the head does not move.
- A merge whose other head named a batch that only an absent node holds: it publishes, and the batch is
  logged.
- All of `control` unheld, all carried: it publishes.
- A claim that does not finish: refused with `why`; the next try publishes.
