# The lease-bound secret: design

Status: shape agreed with Manannan, 2026-12-01. Design confirmed by the maintainer on 2026-11-30 (relayed by
Manannan, its Decision 19). Not built. For Manannan's registrar credential and its 0.5.0 release.

## What it is

A secret, such as a registrar credential, that only the current holder of a named lease can open, that survives
the holder going away, and that no single node other than the holder can read.

- The secret is sealed by AES-256-GCM under a fresh 256-bit data key.
- The data key is wrapped to the holder's wrap key (wrap/2, the hybrid KEM X25519MLKEM768) at the lease's epoch.
- The data key is also split k-of-n by Shamir to custodians. Each custodian checks the lease before it returns its
  share, so a new holder after a takeover reassembles the key without the old holder.
- n = min(members, 5), k = n/2 + 1. Too few shares to be had: the secret is parked as needing re-entry.
- No RSA and no classical-only exchange: keys and shares are wrapped with Dagda's node wrap, wrap/2
  (`domain/wrap.h`, `TODO/2026-12-06-wrap2.md`): each node advertises its KEM key's SHA-384 digest, a peer fetches
  the key from the node over Dannan's authenticated per-node path (`domain::WrapKeys::fetch`) and checks it against
  the digest; the wrapper's identity is the certificate Dannan's handshake proved against the CA.
- The secret is never printed or logged, and it is held in Dannan's secure memory.

## Manannan's answers (2026-12-01)

1. **Any member may put**, not only the holder. The operator enters the credential through the admin API on
   whichever node they reach, and sealing needs only public keys: the holder's wrap key and the custodians'.
2. **open() on a non-holder refuses at once**, naming who holds the lease. Manannan takes the lease first; waiting
   would hide a lost lease.
3. **Dagda rotates on its own when a custodian is revoked**, since it owns the custodian set. A member that is only
   absent does not force a rotation. Manannan calls rotate() itself only when the operator asks.

## Contract (a version after the caught-up signal's)

- `put(scope, name, lease, secret, deadline, executor, done)` gives `SecretEvidence {finished, epoch, custodians,
  k, n, why}`. Any member may put. It seals the secret, wraps the data key to the lease's current holder at its
  epoch, and wraps each custodian's share to that custodian. A lease with no holder yet: the wrap waits for the
  first holder, who reassembles from shares.
- `open(scope, name, deadline, executor, done)` gives `SecretOpened {finished, secret, epoch, why}`. A non-holder is
  refused at once, with the holder named. A holder whose wrap is at its epoch unwraps locally. After a takeover it
  asks the custodians: each checks that the lease names the asker at an epoch at least the one asked, then returns
  its share wrapped to the asker. The holder reassembles the data key from k shares and rewraps it to itself at its
  epoch. Only shares travel, each wrapped to one node.
- `rotate(scope, name, deadline, executor, done)`: a fresh data key and fresh shares; the old wrap and shares are
  dropped. Called by Dagda on a custodian's revocation, and by a host when its operator asks.
- `reenter(scope, name, secret, deadline, executor, done)`: the operator supplies the secret again when fewer than k
  shares can be had.
- `status(scope, name)` gives `{holder, epoch, custodians, k, n, needs_reentry}`, waits on nothing, and never shows
  key material.

Records live in one head space, `secret`, that every node opens, as the lease space is: the sealed secret, the
holder's wrap and each custodian's wrapped share, keyed by scope and name.

## Open

- **How Dagda learns of a revocation.** Settled with Dannan (2026-12-01): there is no event today
  (`Identity::revocations()` is read on demand), and Dannan 0.13.0 adds a watch on Identity that posts each
  revocation applied on the node, local or propagated, to the caller's executor. Dagda subscribes to it and rotates;
  so the secret builds on Dannan 0.13.0.
- **Custodian choice.** n of the active members, preferring nodes in different failure domains when the roster says
  so; otherwise the lowest node ids. Re-split when a custodian leaves for good (revoked), not when it is absent.

## Tests first

- A secret put on a non-holder opens on the holder, and on no other node.
- A takeover: the old holder gone, the new holder opens through k shares and rewraps at its epoch.
- A custodian answering a non-holder, or a holder at an older epoch, refuses.
- Fewer than k custodians reachable: `needs_reentry`; `reenter()` restores it.
- A custodian revoked: Dagda rotates, and the revoked node's share opens nothing.
- An absent custodian forces no rotation.
- Nothing logs or prints the secret, the data key or a share.
