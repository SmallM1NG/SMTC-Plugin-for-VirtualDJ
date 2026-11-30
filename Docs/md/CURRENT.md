# How Current Mode Works

**English** · [中文](CURRENT_zh.md)

Current mode automatically identifies the Deck the audience is actually hearing, then publishes that Deck's track information, cover, playback state and timeline to SMTC. It does not analyze audio waveforms or simply select a playing Deck. Selection uses the `is_audible`, `get_volume` and `get_filepath` values provided by VirtualDJ.

## Per-poll scan

The plugin scans Decks 1-4 at the configured Polling Interval, which defaults to 100 ms. For each Deck, it retains the audible state, current track path and the volume sampled before admission to the candidate queue.

`is_audible` determines whether a Deck can become a candidate. Play or pause state is not used as a separate audibility test; the value returned by VirtualDJ is the admission source. A temporary query failure is not treated as inaudible or empty, and later track validation prevents incomplete results from being published.

## Volume Threshold

Volume Threshold is the admission threshold for a new Deck, not a continuous comparison of Deck volumes.

With the threshold at 80%, an audible Deck enters the candidate queue when its volume reaches 80%. After admission, falling below 80% does not remove it while the Deck remains audible and its path is unchanged. At 0%, the plugin skips the volume query and admits any audible Deck with a loaded path.

Changing the threshold does not clear tracks already in the queue. The new value applies only to Decks that have not yet been admitted.

## Candidate queue and switching order

Current uses a candidate queue to preserve the order in which Decks enter the mix. A newly qualified Deck is appended to the back, and the Deck at the back is the current source.

If Deck 1 enters first and Deck 2 enters later, Current selects Deck 2. When Deck 2 becomes inaudible or changes track, it leaves the queue. Deck 1 becomes current again if it is still valid.

When several Decks qualify during the same scan, the lowest Deck number wins. The implementation appends Decks from 4 down to 1, so the lowest number is appended last and ends at the back of the queue.

## Track changes and identity validation

A candidate identity combines the Deck number and file path. When a Deck changes track, the previous path becomes invalid, the new track's sampled volume resets to zero, and the new track must satisfy the admission conditions again.

After selecting a Deck, the plugin reads `loaded`, `play` and `get_filepath`, then verifies the loaded state and path again. VirtualDJ host queries are not transactional. This final check rejects a snapshot that spans a track change and prevents fields from two tracks being published together.

When the same track moves between Decks, Current reuses the text and cover already obtained, while playback state, timeline, control target and TARGET switch to the new physical Deck.

## When no new candidate exists

An empty candidate queue does not immediately clear SMTC. If the last published track is still loaded on its original Deck and the path is unchanged, the plugin continues reading playback state and progress from that Deck. This prevents the SMTC card from disappearing when no new Deck has qualified after a transition.

If the previous Deck is unloaded, or its path changes to a track that has not qualified through Current, the plugin retains the previous card in a detached, non-controllable state and shows it as paused. The unqualified replacement is not published, and TARGET no longer reports a controllable Deck.

## When all Decks are empty

The plugin confirms an empty session only when the `loaded` query succeeds and returns 0 for all four Decks. It then clears the title, artist, album, cover, timeline, control target and candidate queue, and TARGET displays `—`.

If any Deck query fails, the plugin retains the last display instead of treating an incomplete read as four empty Decks.

## Sandbox preview

Sandbox takes priority over Current selection. While Sandbox is active, the plugin retains the previously published card, TARGET, playback state, rate and timeline. Preview tracks are not admitted to the Current queue, Windows playback, navigation and seek commands are rejected, and an unpublished Publish Together candidate is cancelled.

After Sandbox ends, the plugin rescans the normal playback environment and recalibrates the Current source and timeline.

## Publication and control

After Current resolves a valid Deck, the plugin reads and publishes that Deck's text, cover, playback state and timeline. TARGET displays the concrete Deck number after selection succeeds.

Play, pause, previous, next and seek requests from Windows are bound to the track snapshot captured when the request is queued. Before execution, the plugin revalidates the source setting, Deck number, file path and revision. A stale request cannot control a replacement track.

Current follows one rule set throughout: the most recently qualified audible Deck has priority; Volume Threshold controls admission only; audibility and path determine whether an admitted track remains; the previous track is retained when no new candidate exists; and SMTC is cleared only after all four Decks are confirmed empty.
