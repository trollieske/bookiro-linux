# Bookiro sync format, version 1

Reading and listening positions, bookmarks and highlights travel through a folder the user already shares between devices, for example with Syncthing, a mounted cloud folder or a network share. The folder must be moved between devices by something else, or lie on a server that Bookiro reaches itself over FTP, FTPS, SFTP, SMB or WebDAV. Then Bookiro keeps a copy, fetches the other devices' files into it, merges there and sends back only its own file, and only when it changed.

Linux implements this format. **The Android app does not yet.** The Android notes below come from reading [main at 7d18853](https://github.com/trollieske/bookiro/tree/7d18853fb3c8412d8a56fbf2c320fe93ef463b8c) and have not been tested on a phone.

## Files

Each device writes only `bookiro-sync-<device>.json` and reads all files matching `bookiro-sync-*.json`. No file has two writers. Conflict copies are ordinary input. Files are replaced atomically and only when something changed. On a server, a device's file is overwritten in place, so another device may meet half a file. It skips that one and reads it the next time. Unreadable files and unknown versions are skipped and left alone, except that a device rewrites its own file. At most 200 files are read.

```json
{"format": "bookiro.sync", "version": 1, "device": "a1b2c3d4",
 "items": {"file:<sha256>": {
   "position": {"updated": 1798153200000, "locator": {}},
   "marks": {"<id>": {"updated": 1798153200000, "kind": "highlight", "label": "…", "locator": {}},
             "<id>": {"updated": 1798153300000, "deleted": true}}}}}
```

A device also passes on what it learned about items it doesn't have.

## Identity

| Item | Name |
| --- | --- |
| Book or audio file | `file:` + SHA-256 of the size in bytes as decimal text, a newline, then the content. Files over 128 KiB use the first and last 64 KiB. |
| Podcast episode | `episode:` + SHA-256 of Android's `PodcastIdentity.stableIdentity`, including `PodcastUrls.normalize` and the fallback for a missing or repeated GUID. |

Renaming or moving a file keeps its identity. Editing tags or metadata, or converting the file, makes a new item. Titles, paths and feed addresses are never written. **Highlighted text and the words around a position are, unencrypted.**

## Positions

- Text: a Readium Locator with `href`, `locations.progression`, `locations.totalProgression` and `text`. The quoted words nearest the progression decide. Without a match, progression does.
- PDF and comics: `locations.position`, counted from 1.
- Audio: `ms`, `duration` and `finished`, one position per file. A multi-file audiobook on Android must convert between its book timeline and `audio_tracks`, using the most recently updated track.

## Conflicts

- `updated` is Unix time in milliseconds for the user's last actual move. Opening, reflowing or receiving is not a move.
- The latest position wins, also when it is further back. Marks are merged one by one by ID, and the latest edit or deletion wins.
- Positions from before sync have `updated` 1, so any real move beats them. Equal times are settled by a fixed order that is the same on every device: deleted, finished, furthest, then the sorted JSON.
- Times over 24 hours ahead are ignored. Devices need roughly correct clocks.

## Known limits

- Linux books get a text position and mark anchors the first time they are opened after the upgrade.
- Episodes imported earlier get their shared name at the next feed refresh.
- MOBI, AZW and FB2 use total progression and quotes. Different converters can land differently.
- Android needs a table for sync IDs and deletions, a folder picker and a worker. It must store locators in `anchor_cfi` and `start_cfi`, where its EPUB reader already looks.
