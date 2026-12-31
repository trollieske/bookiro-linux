<div align="center">

<img src="share/mark.png" width="96" alt="">

# Bookiro

**Your books, audiobooks and podcasts in one beautiful Linux app.**

Pages that curl under your finger. A player that shows you the sound.<br>
No account, no analytics, and your library stays on your machine.

![Opening a book from the shelf in Bookiro and turning its pages](docs/bookiro.webp)

</div>

## A book that feels like one

Pick a cover and the book lifts off the shelf, opens, and lies there with two pages side by side. Pull a corner and the paper bends with your hand, print on both sides, shadow and all. Let go halfway and it falls back. Or just press a key and read on.

![A page in mid-turn, with the text on both sides of the paper](docs/book.png)

- **Yours to set.** Three typefaces, any size, line spacing and four paper colors. Prefer to scroll? Switch to Scroll.
- **Keep what matters.** Bookmarks, highlights, contents and search, and always back on the line where you left off.
- **EPUB, PDF, comics and plain text**, plus DRM-free Kindle books through Calibre.

## Listen on from where you stopped

![The library, with an audiobook playing along the bottom](preview.png)

- **See the sound.** The waveform shows pauses and chapters, so you can find your way back to a sentence. The bars in the Bookiro mark follow the voice.
- **Fall asleep in peace.** The sleep timer ends with the chapter and fades out softly. One key gives you 15 more minutes.
- **Podcasts too.** Search Apple Podcasts or paste any RSS feed, then stream or download.
- **Media keys and speed**, with the speed remembered.

## Small when you need the space

<img src="docs/compact.png" width="380" align="right" alt="The compact Bookiro panel with a book open">

Press **Ctrl+M** and the book moves into a small panel beside your work, on the same page. Drag it, snap it and resize it like any other window. It remembers where you put it.

On [Omarchy](https://omarchy.org) you also get a button in the bar: left-click for the panel, middle-click for the library, right-click to play or pause. Bookiro can follow your desktop theme live, or wear its own black and lime.

Made for the mouse, touchpad, touchscreen and keyboard, and for every window from a narrow tile to a full desktop. Press **?** for all the shortcuts.

<br clear="right">

## And a shelf that looks after itself

- **Drop in a folder.** Bookiro lists what is there and never moves or changes your files.
- **Missing titles and covers** are found online when you ask for it, and only certain matches are used.
- **Pick up on another Linux machine.** Places, bookmarks and highlights sync through a folder you already share, for example with Syncthing, or one on your own server.
- **Your server, one click away.** Browse folders on a NAS, an FTP server or a Windows share, and fetch a book or the whole folder. Follow a folder and new books come by themselves.
- **Downloads you can see.** Pick as many as you like. Several come at once, each with its own progress, and you can pause, reorder or cancel. The queue is still there after a restart.
- **More ways in:** public Calibre catalogs (OPDS), direct links and torrents.
- **English, Norwegian and Danish.**

The first time you start Bookiro, a short illustrated book shows you around. It is a real one, so go ahead and pull the corner.

![The introduction: a small illustrated book in Bookiro, with a page being turned](docs/welcome.png)

## Install

> **Linux preview. Manual setup required.** Build the companion app below before you enable the Omarchy bar button. The app also runs without it.

On Arch or Omarchy, install what Bookiro is built with:

```sh
sudo pacman -S --needed base-devel cmake git qt6-base qt6-declarative qt6-multimedia qt6-multimedia-ffmpeg qt6-shadertools qt6-svg qt6-wayland ffmpeg python dbus
```

Then build, test and install it into your home folder:

```sh
git clone https://github.com/trollieske/bookiro-linux.git
cd bookiro-linux
bin/test
cmake --install build --prefix "$HOME/.local"
bookiro
```

`bin/test` builds the app and takes some minutes. `bin/build` only builds it. `~/.local/bin` must be on your PATH.

<details>
<summary><b>Optional packages</b></summary>

<br>

| For | Install |
| --- | --- |
| PDF | python-gobject, python-cairo, poppler-glib |
| Comics | libarchive |
| DRM-free Kindle books | calibre |
| Torrents | libtorrent-rasterbar with its Python bindings |
| Servers and direct links | curl |
| Windows and NAS shares (SMB) | smbclient |
| Keeping server passwords in the keyring | libsecret |
| Finding servers on your network | avahi |

Qt 6.10 or newer is recommended. From that version on, a podcast stream that goes silent is given up and opened again.

</details>

### The Omarchy bar button

Enable Bookiro in Omarchy Plugins after installing the app, or install the widget by hand:

```sh
id=io.github.trollieske.bookiro
target="$HOME/.config/omarchy/plugins/$id"
mkdir "$target" &&
  cp -r manifest.json BarWidget.qml i18n LICENSE "$target/" &&
  omarchy plugin validate "$target" &&
  omarchy plugin enable "$id" --section right
```

The widget needs Omarchy, Quickshell and dbus-send. Reading, decoding, imports and torrents run outside the shell.

## Your privacy

No Bookiro account and no analytics. Your library, places and notes are kept in `~/.config/Bookiro`. Bookiro goes online when you use something that needs it:

- **Podcasts** contact Apple for searches, and the show's own servers for feeds, pictures and episodes.
- **Title and cover lookup** sends a title, creator or ISBN to Apple and Open Library, and to the National Library of Norway for Norwegian books. File paths are never sent.
- **Your servers** are contacted when you browse them, and every half hour if you follow a folder there. Passwords are kept in the system keyring, or only until you quit.
- **Torrents** show your IP address to peers. Only transfer what you have the rights to.

Backups and sync folders are not encrypted. The [guide](docs/GUIDE.md#storage-and-network) has every detail.

## Good to know

This is a preview. Progress does not sync with the Android app yet, highlights work in text books but not in PDF and comics, and touch has not been tested on real hardware. [PARITY.md](PARITY.md) keeps an honest list of what works and what is missing. Found something? [Open an issue](https://github.com/trollieske/bookiro-linux/issues).

## Remove

```sh
omarchy plugin disable io.github.trollieske.bookiro
rm -r ~/.config/omarchy/plugins/io.github.trollieske.bookiro
```

Then remove the files listed in `build/install_manifest.txt`. Your books are never touched. Settings are in `~/.config/Bookiro`, the cache in `~/.cache/bookiro` and downloads under Bookiro in your Downloads folder, should you want those gone as well.

## More

[Guide](docs/GUIDE.md) · [Status](PARITY.md) · [Sync format](SYNC.md) · [Bookiro for Android](https://github.com/trollieske/bookiro)

The Linux code uses the [MIT license](LICENSE). The Bookiro icon and logo are separate brand assets. The pictures show a made-up library of classics, with text from *Alice's Adventures in Wonderland*.
