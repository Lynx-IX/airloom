# Airloom visuals feed (v1)

Airloom can tell a visuals app on the same computer (LumaTRX first) what every loop, sample,
group, input and instrument is doing, so a visual can follow one loop instead of the whole mix.
It sends numbers, not audio: levels, hits, on/off and the beat.

## Transport

- **UDP**, one JSON object per datagram, UTF-8, to **127.0.0.1 port 9123** (this computer only).
- About **30 packets a second** while the feed is on (Airloom's meter rate). Every packet is
  complete: a receiver can start listening at any time and lose packets without harm.
- Turned on in Airloom under **Settings > Sync > Send to visuals**; it remembers the choice.
- When the feed stops (switched off, Airloom quitting) Airloom sends `{"app":"Airloom","v":1,"bye":true}`.
  A receiver should also treat ~1 s of silence as "Airloom gone".

## Packet

```json
{
  "app": "Airloom",
  "v": 1,
  "seq": 1234,
  "bpm": 120.0,
  "beat": 37.42,
  "beatsPerBar": 4,
  "running": true,
  "sources": [
    { "id": "ch:4f1c...", "name": "Kick loop", "group": "Drums", "kind": "loop",
      "level": 0.42, "hits": 17, "on": true },
    { "id": "grp:9a2e...", "name": "Drums", "group": "", "kind": "group",
      "level": 0.55, "hits": 21, "on": true },
    { "id": "master", "name": "Master", "group": "", "kind": "master",
      "level": 0.61, "hits": 30, "on": true }
  ]
}
```

| Field | Meaning |
|---|---|
| `app`, `v` | Always `"Airloom"` and `1` for this format. Ignore packets with a higher `v` you don't know. |
| `seq` | Counts up by one per packet (wraps at 2^31). Use it to drop late or duplicate packets. |
| `bpm` | Airloom's tempo. |
| `beat` | Beats since Airloom's beat 1 (fractional). `beat % beatsPerBar` is the place in the bar; `beat % 1` the place in the beat. Follows Link and MIDI clock when Airloom does. |
| `beatsPerBar` | From the time signature (4 for 4/4, 6 for 6/8). |
| `running` | True while any loop is playing (the beat is meaningful). |
| `sources` | Every source, every packet, in Airloom's order. |

A **source**:

| Field | Meaning |
|---|---|
| `id` | Stable across packets and sessions: `ch:<uid>` for a channel, `grp:<uid>` for a group, `in:<n>` an input strip, `inst:<n>` an instrument, `live:<uid>` a live group, `master`. Use it to remember a user's choice; show `name`. |
| `name` | What the performer calls it (a channel's label or file name, a group's name...). Can change. |
| `group` | The group a channel is in (empty for groups, inputs, instruments, master). |
| `kind` | `loop`, `sample` (a one-shot), `group`, `input`, `instrument`, `livegroup`, `master`. |
| `level` | Peak level over the last ~33 ms, after the source's fader and effects: 0 is silence, 1 is full scale (can briefly exceed 1). Linear, not dB. |
| `hits` | A counter that goes up by one at each strong attack (a drum hit, a pluck). Compare with the last packet: if it went up, there was a hit. A counter, so a lost packet never loses a hit. |
| `on` | The loop/sample is playing (channels), or the source isn't muted (others). |

Hits are found in Airloom: a level well above that source's recent average (more than 1.5× it and rising,
and above 0.08), at most one per 90 ms.

## For receivers

- Bind UDP 127.0.0.1:9123; read without blocking; keep only the newest packet each frame.
- Smooth `level` on the visual side (attack fast, release ~150 ms) for a steady look at 60 fps.
- Offer the sources by `name` (grouped by `group`/`kind`), store the `id`.
- Nothing to send back; Airloom doesn't listen.
