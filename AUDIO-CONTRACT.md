# Audio track contract

Version 1, 2026-12-24. How Instant Replay (the **writer**) names the audio tracks of a clip, and how [premier-slop](https://github.com/MrMinyUkho/premier-slop) (the **reader**, a player and editor) understands them. Change this file first, then the code on either side.

**Status:** agreed, not implemented yet. Instant Replay still writes the [old names](#old-names). premier-slop 1.0.0 only knows that a first track called `Mix` or `mix` must not be added to the others.

## Track names

| Name | Contents | How many |
|---|---|---|
| `mix` | Everything together, for players that play one track | 0 or 1 |
| `app-1`, `app-2`, … `app-N` | One application with its child processes, in the order of the settings | 0 or more |
| `other` | System sound that is not in any `app-N`. Without `app-N` tracks: all system sound | 0 or 1 |
| `mic-1`, `mic-2`, … `mic-N` | One microphone, in the order of the settings | 0 or more |

- Lower-case ASCII, a hyphen before the number, numbers from 1 without gaps or leading zeros.
- A name is unique within a file.
- One microphone is `mic-1` and one application is `app-1`, never without the number.

## Where the name is stored

| Field | Contents |
|---|---|
| `handler_name` | The name from the table. **Only this field decides what a track is.** |
| `title` | Text for people, for example `Discord`. Optional: the same name if there is nothing better. For `mix` always `mix`. |

Both survive in MP4 and MKV. FFmpeg reads the `title` of an MP4 track back as `name`, and the MKV tag as `HANDLER_NAME`, so compare field names without case.

## Recording modes

| `[Audio] Tracks` | Tracks in the file |
|---|---|
| 1 | `mix` |
| 2 | `other`, `mic-1` |
| 3 | `mix`, `other`, `mic-1` |
| 4 | `mix`, `app-1`, `other`, `mic-1` |
| 5 | `mix`, `app-1`, `app-2`, `other`, `mic-1` |

Later modes keep the same order: `mix`, all `app-N`, `other`, all `mic-N`.

## Rules for the writer

1. If there is a `mix`, it is the first audio track and the only one with the `default` flag.
2. Every track of the mode is present, even if the application is not running or the microphone is off. Such a track is silent.
3. All tracks share one clock: the same start and the same length. No shifts between them.
4. A source has the same level in its own track and in `mix`, volume settings included.
5. `app-N` is tied to its place in the settings. It does not change when the application restarts.

## Rules for the reader

1. Find tracks by name, not by position.
2. **Never add `mix` to the other tracks.** Play either `mix` alone or everything except `mix`.
3. Viewing: `mix` if there is one, otherwise the sum of all tracks.
4. Editing and export: `mix` is muted at first, the other tracks play. The user can unmute it.
5. An unknown name is an ordinary track. If no name is known, it is an ordinary file: all tracks are added.
6. Compare without case and accept the old names.

## `mix` is not always the exact sum

- **Five tracks:** `mix` is taken from the whole output device, while `app-1`, `app-2` and `other` come from separate captures per process. `mix` can hold sound that is in no other track: protected streams, system sounds without a process, an application in its first two seconds.
- Each track is limited to the range −1…1 on its own, so loud places of `mix` can be clipped where the separate tracks are not.

So `mix` is the reference for "what was heard", and the separate tracks are for editing. A reader must not check for `mix` by comparing the sound.

## Old names

Clips that already exist keep these names. A reader accepts them forever.

| Old | New |
|---|---|
| `Mix` | `mix` |
| `Application`, `App 1` | `app-1` |
| `App 2` | `app-2` |
| `Other apps`, `System` | `other` |
| `Microphone` | `mic-1` |

## To do in Instant Replay

- [ ] Write the new names in `Job::write` (`src/main.cpp`): the name to `handler_name`, the executable name to `title` of `app-N`.
- [ ] Update the names in both READMEs.
- [ ] Later: more than two applications and more than one microphone.
