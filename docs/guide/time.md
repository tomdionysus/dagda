# The problem is Time {#time}

**Every node of a Dagda cluster must keep its wall clock synchronised to a common source, and must
not start the store until it is.** This is a requirement of running Dagda, not a tuning. Install a
time daemon on every machine before the first node starts, and order the hosted system's service
after it. The rest of this page says why, and then how, platform by platform.

## Why the clocks matter

The order of writes does not depend on the wall clocks. Every register write takes a hybrid
logical clock stamp, and a stamp is always kept above every stamp the node has already seen, so a
write made after a node has seen a peer's write sorts after it whatever the two wall clocks say.
See @ref registers "Registers".

Everything else about time does depend on them:

- **A peer's writes are admitted against this node's clock.** A head offered by a peer is merged
  only if the highest stamp it carries is within `max_ahead` of this node's wall time: five seconds
  by default (Dannan's `cluster.hlc_max_ahead_ms`). A head further ahead is refused and offered
  again later. Two nodes more than five seconds apart therefore stop taking each other's register
  writes until the clocks agree again, while each still accepts writes of its own. Those writes are
  acknowledged by their writer and reach nobody else.
- **A node out of bounds stops writing.** Dannan probes every peer's clock on each heartbeat. A node
  whose clock is more than two seconds (`cluster.clock_offset_ms`) off more than half of the agreed
  roster issues no stamps: every register commit on it is refused at once with
  `ClockOutOfBounds`, and the node logs "this node's clock is more than 2000 ms off more than half
  of the agreed roster". It recovers by itself once the clock is back within the bound.
- **Concurrent writes are decided by stamp.** Two writes to one register that neither node had seen
  the other make are settled last-writer-wins. Skew inside the bounds tips which one wins; the
  bounds keep any one node from winning every time.
- **A clock set ahead leaves stamps in the future.** A node that wrote while its clock was ahead
  stores stamps ahead of real time. A clock gets ahead in three ways, the most likely first: a bad
  time source (a misconfigured or faulty server, or a bad GPS receiver), a date set by hand, or a
  restored image whose saved time is later than now. Any later write in that space would stamp
  above them, and every peer would refuse it as ahead, so Dagda refuses it first: while the space's
  highest stamp is more than `max_ahead` past this node's wall time, every commit there throws
  `RegisterStampAhead`, naming the space and how far ahead it is, and nothing is written. The node
  logs one error line when this begins (on start, too, if the space opens that way) and one info
  line when it ends, and Status shows `dagda.heads.<space>.stamp_ahead_ms` and
  `dagda.heads.<space>.stamp_ahead_refusals`. A few seconds ahead clears by itself as real time
  passes the stamps. Correcting the clock does not take the stamps back. Reads are not affected.
  Further ahead, rewrite the space with `dagda-restamp`: see
  @ref restamp "Rewriting a space stamped ahead".

The bounds are deliberately tight. A bound of minutes would let one bad clock decide every
conflict for minutes. Keep every node's offset well under a second; a working time daemon keeps it
to milliseconds.

Drift is not the danger. Any daemon slews a drifting clock back long before it reaches two seconds.
A clock that is behind is not the danger either. Writes made before it is synchronised are refused
by the two-second rule, or stamped above the highest stamp already seen. Neither leaves a stamp in
the future. The danger is a clock set ahead, and a store started on it. So use time sources you
trust, never set a node's date by hand while its store can run, and check the clock before
starting a node put back from an image.

## What to install

On every machine that runs a node:

1. A time daemon, synchronising to the same sources as the other nodes. **chrony** is the
   recommendation everywhere it is available: it corrects a wrong clock quickly at boot, copes
   with networks that come and go, and reports its state clearly. `systemd-timesyncd` and `ntpd`
   (NTPsec or the classic NTP daemon) are acceptable. Run exactly one.
2. A wait for synchronisation before the hosted system starts (see "Starting after the clock").
3. A check that it worked (see "Checking").

### Debian, Ubuntu and Raspberry Pi OS

chrony:

```bash
sudo apt install chrony          # replaces systemd-timesyncd if that was installed
sudo systemctl enable --now chrony
```

Debian's `/etc/chrony/chrony.conf` already has a public pool, `makestep 1 3` (step the clock
during the first three updates if it is more than a second out, slew it after that) and
`rtcsync`. Keep those. To point every node at your own servers instead of the pool, replace the
`pool` line with one line per server:

```
server ntp1.example.internal iburst
server ntp2.example.internal iburst
```

systemd-timesyncd, if you would rather keep it (Raspberry Pi OS and many minimal Debian installs
already run it):

```bash
sudo apt install systemd-timesyncd
sudo timedatectl set-ntp true
```

Its servers are `NTP=` in `/etc/systemd/timesyncd.conf`.

NTPsec, if you need a full NTP daemon:

```bash
sudo apt install ntpsec
sudo systemctl enable --now ntpsec
```

**Raspberry Pi.** Most Pis have no battery-backed clock. A Pi boots with the time
`fake-hwclock` saved at its last shutdown, so it starts behind, and stays behind until the time
daemon reaches a server. That leaves no stamp in the future, but the node refuses its own commits
until its clock is within two seconds of its peers. The wait below keeps the store from starting
before then. A Pi 5 has a
real-time clock, but it keeps time across power loss only with its battery fitted.

### Fedora, RHEL, Rocky Linux and AlmaLinux

chrony is installed and enabled by default. Check that it is running:

```bash
sudo dnf install chrony
sudo systemctl enable --now chronyd
```

The configuration is `/etc/chrony.conf`; the same `server` lines apply.

### Arch Linux

```bash
sudo pacman -S chrony
sudo systemctl disable --now systemd-timesyncd
sudo systemctl enable --now chronyd
```

### Alpine Linux

```bash
sudo apk add chrony
sudo rc-update add chronyd default
sudo rc-service chronyd start
```

OpenRC has no `time-sync.target`; start the hosted system from a script that runs the wait in
"Starting after the clock" first.

### macOS (development only)

macOS keeps its own clock with `timed`. Make sure network time is on:

```bash
sudo systemsetup -setusingnetworktime on
sudo systemsetup -getnetworktimeserver
```

To correct a clock that is out by hand: `sudo sntp -sS time.apple.com`.

### Containers

A container shares its host's clock and cannot set it. Run the time daemon on the host, never in
the container, and check the host. A container started at boot must still wait for the host's
clock (in a systemd unit, `After=time-sync.target` on the unit that starts it).

### Virtual machines

A guest's clock can jump when it is paused, resumed, migrated or restored from a snapshot. Run
chrony in the guest as on any machine. On KVM, also give it the host's clock as a source
(`modprobe ptp_kvm`, then `refclock PHC /dev/ptp0 poll 2` in chrony's configuration). A guest
restored from a snapshot is a node put back from a backup, and a snapshot whose saved time is
later than now sets the clock ahead: see @ref restore "Restoring a node from a backup".

### A network without internet access

Give the cluster its own time server and point every node at it, so every node at least agrees
with every other. On the server, in chrony's configuration:

```
local stratum 10
allow <lab address>/8
```

with the `allow` range set to the cluster's network, and on every other node `server <address> iburst`.
Better still, give the server a real source: a GPS receiver with a pulse-per-second
output, or a battery-backed clock. With no source at all the nodes agree with each other but
drift from real time together. Dagda copes with that; anything comparing their times with the
outside world does not.

## Starting after the clock

The hosted system's service must not start until the clock is synchronised.

With systemd, enable the wait service for the daemon you run:

```bash
sudo systemctl enable chrony-wait.service                    # chrony
sudo systemctl enable systemd-time-wait-sync.service         # systemd-timesyncd
```

and order the hosted system's unit after the time target, in its `[Unit]` section:

```
[Unit]
Wants=time-sync.target
After=time-sync.target
```

`time-sync.target` is reached only once the wait service has seen the clock synchronised. Without
a wait service it is reached at once, and the ordering does nothing.

Without systemd, run the daemon's own wait first: `chronyc waitsync 60 0.1` (up to 60 tries, until
the offset is under 0.1 seconds), or NTPsec's `ntpwait`.

## Checking

On each node:

```bash
chronyc tracking       # "System time" is the current offset; "Leap status" must be Normal
chronyc sources -v     # the servers, and which one is selected (*)
timedatectl status     # "System clock synchronized: yes"
```

For systemd-timesyncd, `timedatectl timesync-status`; for NTPsec, `ntpq -p`.

Dannan measures every peer's clock offset itself. If a node logs that its clock is more than
2000 ms off more than half of the roster, its time daemon is not working: fix the daemon, and
the node starts writing again by itself.

## Rewriting a space stamped ahead {#restamp}

When a space's stamps are too far ahead to wait for (`dagda.heads.<space>.stamp_ahead_ms` in hours
or years), `dagda-restamp` rewrites them. It writes one new commit on the space's head: every
register stamped at or below a time you give, `--at`, keeps its stamp, and every register stamped
above it is moved to just above `--at`, in the same order. Values, tombstones and expiries are
untouched, and so is which of two writes to one register wins. The commit records that it is a
restamp, of which head, at which time.

Every node holding the space must be rewritten, in step. A node still holding the old head would
merge the new one with it, keep the higher stamp of each register, and put the space back ahead.
So the tool's output depends on its inputs alone: the same head and the same `--at` give the same
commit, byte for byte, on every node.

1. **Stop every node holding the space.** The tool takes the state's and the control store's
   locks, as a node does, and refuses while a node has them.
2. **On each node, print the head.**

   ```bash
   dagda-restamp --state <dir> --node-state <dir> --cluster-key <file> --passphrase-env <var> \
                 --space <name> --print
   ```

   The options that open the node's state are `dagda-migrate`'s: `--state` is Dagda's state
   directory, `--node-state` Dannan's (the node's id and key custody), `--cluster-key` the cluster
   key file, and the custody's key `--passphrase-env VAR` or `--credential NAME [--credentials-dir DIR]`,
   as `dannan-node` takes it; `--control` names the control store when it
   is not `<state>/metadata-objects`.

   It prints one line: the head's id, the generation the rewrite will write, the highest stamp
   beside this machine's wall clock, and how many registers are ahead. **Check that every node
   prints the same head id.** If they differ, the nodes had not converged when they stopped:
   start them on a correct clock long enough to converge, then stop them and start again here.
3. **On each node, rewrite it,** with the same head and the same `--at` everywhere:

   ```bash
   dagda-restamp --state <dir> --node-state <dir> --cluster-key <file> --passphrase-env <var> \
                 --space <name> --head <id> --at <unix ms>
   ```

   Pick `--at` at or before now on every node's clock. The tool refuses an `--at` ahead of this
   machine's clock (that only moves the problem), a `--head` that is not the stored head, a space
   that is not an HLC register space, and registers ahead that would not fit at or below this
   machine's clock when moved; it then says how many need room and how many fit, and you pick an
   earlier `--at` or wait. A refusal writes nothing.
4. **Read the report.** After the rewrite the tool prints this node's clock ceiling beside its
   wall. Dannan never stamps below a node's persisted ceiling, so a node whose ceiling is still
   ahead goes on refusing its own commits after the rewrite. The report says so, and gives the two
   ways out: wait until real time passes the ceiling, or rejoin the node under a new identity, as
   a fresh node that takes the space from its peers. Where the ceiling is sealed by key custody,
   the tool cannot read it and says so; read it with `dannan-custody ceiling`. Give
   `--max-ahead-ms` when the node's `hlc_max_ahead` is not the default 5000. Run again with the
   same `--head` and `--at`, the tool finds its own commit and writes nothing; exit codes are 0
   done, 1 refused or failed (the reason on standard error), 2 a usage error.
5. **Start the nodes.**

If a node is started before it was rewritten, it and the rewritten nodes refuse each other's heads
rather than merge them, so the space is not put back ahead. Each logs one error line saying which
node to stop and the exact `dagda-restamp` line to run there, and counts the refusals in
`dagda.heads.<space>.stamp_ahead_peer`. Stop that node and rewrite it as in step 3.
