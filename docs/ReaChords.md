# ReaChords

![ReaChords: a chord item above a vocal in the arrange view](reachords.png)

ReaChords adds chord items: a track of chord names you type and edit right in the arrange view.

## Using it

**Insert › New Chords Item** (also Extensions › ReaChords, or the action **ReaChords: Insert chord
item**) adds a chord item on the selected track, over the time selection, else four bars from the
edit cursor. Double-click in it to type a chord (Enter saves, Esc cancels,
empty deletes); drag the lines between chords. Chords are kept in quarter notes from the item's
start, so they follow tempo changes.

## For other extensions

Other extensions read the project's chords through REAPER's API:
`int ReaChords_GetChord(int index, double *start, double *end, char *name, int nameSize)` gives the
index-th chord by start (project seconds, clipped to its item), 0 past the last one.
