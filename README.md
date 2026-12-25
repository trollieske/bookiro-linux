# Bookiro for Linux

A local library for reading, audiobooks and podcasts. Linux preview for Qt 6 and Omarchy. **Manual setup required.** Install the companion app below before using the marketplace widget. Progress stays local unless you choose a sync folder. Linux devices can share it. The Android app cannot yet. See [supported features and limitations](PARITY.md). Left-click the bar button to toggle the compact panel. Middle-click to open or focus the tiled window. Right-click to play or pause. The reader, decoder, imports and torrents run outside the shell.

![Bookiro with a synthetic library](preview.png)

![Compact Bookiro panel](compact.png)

## Install the companion app

```sh
git clone https://github.com/trollieske/bookiro-linux.git
cd bookiro-linux
```

On Arch, build with base-devel, cmake, Qt 6 (base, declarative, multimedia, multimedia-ffmpeg, svg and wayland), FFmpeg, Python 3 and D-Bus. Install layer-shell-qt before building to anchor the compact panel on Wayland. Add python-gobject, python-cairo and poppler-glib for PDF, libarchive for comics, Calibre for DRM-free Kindle conversions, libtorrent-rasterbar with Python bindings for torrents, curl for direct remote imports and Avahi for local discovery. The bar widget requires Omarchy, Quickshell and dbus-send. The app can run without the widget.

Run from the project root. The app must be on PATH before enabling the bar button.

```sh
bin/test
cmake --install build --prefix "$HOME/.local"
bookiro
```

Enable Bookiro through Omarchy Plugins after installing the app. Alternatively, install the widget manually into a new plugin directory.

```sh
id=io.github.trollieske.bookiro
target="$HOME/.config/omarchy/plugins/$id"
mkdir "$target" &&
  cp -r manifest.json BarWidget.qml i18n LICENSE "$target/" &&
  omarchy plugin validate "$target" &&
  omarchy plugin enable "$id" --section right
```

## Use

- Open Settings → Follow Omarchy theme to use the live desktop palette. Turn it off for Bookiro black and lime. Settings → Welcome to Bookiro reopens the introduction.
- The layout follows the window: a sidebar in wide windows, an icon rail in medium ones and a bottom bar in narrow ones and the compact panel.
- Ctrl+M switches between compact and tiled views. Ctrl+H opens Home. Ctrl+P opens the player. Launch directly with `bookiro --compact`.
- Drop files or a folder onto the window. Ctrl+O opens files and Ctrl+Shift+O imports a directory. The library references originals. Removing an entry leaves the original file alone.
- Press Ctrl+1, Ctrl+2 or Ctrl+3 for books, audio or podcasts. Ctrl+G swaps grid and list. Ctrl+F or / searches the library or open book. The arrow keys walk the covers and Enter opens one. Right-click, long-press or use the ⋮ button for an item's menu. Press ? for the shortcut list.
- In a book use Page Up, Page Down or Space to scroll, Left and Right to page through visible text, Ctrl+D for a bookmark or a selection highlight, F11 for full screen and Escape for the library. Ctrl+T opens the table of contents, Ctrl+B the bookmarks and Ctrl+E the text settings. Drag the slider below the page to move through the book.
- Ctrl+Space toggles the player while reading. Settings (Ctrl+,) holds the skip interval. The player offers speed, a sleep timer and chapters when ffprobe finds them.
- Ctrl+L opens Sources. Paste a feed or magnet, search Apple Podcasts, browse a public Calibre OPDS feed, find advertised LAN services or supply a direct remote file URL. Refresh podcasts manually. Download episodes from their individual menus.
- Open a .torrent file or paste a magnet to queue a download. Only transfer material you have rights to. Peers can see your IP and receive pieces during download. Confirm before starting. Pause stops the job, resume rechecks the files. Queued jobs wait for manual resume after restart.
- Settings → Sync with another device shares positions, bookmarks and highlights through a folder that you already keep in sync, for example with Syncthing. Bookiro checks it at start, every minute and on exit. Files are matched by content, so each device needs its own copy of the same file. The folder holds highlighted text unencrypted. See [the format](SYNC.md).
- Settings exports to a new unencrypted Linux ZIP. This includes local media and podcast URLs, which may contain private tokens. Store it privately. Import only trusted Bookiro ZIPs. Linux import creates a separate media directory. Matching podcast progress can be replaced. See [port status](PARITY.md) for Android compatibility limits.

![Welcome to Bookiro](welcome.png)

## Storage and network

Library metadata, paths, annotations, playback positions, feed and episode URLs and pending torrents are stored in the user settings file under ~/.config/Bookiro. The page and artwork cache (including the last parsed EPUB in plain text) lives under ~/.cache/bookiro. Downloads and restored media live under Bookiro in the system Downloads directory. Source passwords are sent to curl over stdin for the current transfer. Avoid credentials embedded in URLs. Plain HTTP and FTP are unencrypted.

Search sends the query to Apple. Requesting an Open Library cover sends the title to Open Library. Subscription, refresh and playback contact the chosen servers. Discovery uses Avahi. Torrent networking begins on confirmation or resume. The player exposes the current title and playback state on the session bus. No Bookiro account or analytics service is required.

## Remove

Disable the local widget with `omarchy plugin disable io.github.trollieske.bookiro`. Remove the local plugin folder created above. For an app installed using these instructions, inspect build/install_manifest.txt and remove the listed files under ~/.local. Keep the settings, downloads and backups if you want to retain your library.

## Tests

`bin/test -V` runs the Qt integration and Python tests with the desktop bus disconnected. Avoid starting a temporary session bus on a live desktop as this can activate duplicate Wayland portals. `python3 -B tests/local_network.py` and `timeout 30 python3 -B tests/local_torrent.py` exercise loopback transfers. The latter disables DHT, local discovery and port mapping. Optional integration inputs are BOOKIRO_TEST_MEDIA (a test folder of EPUB and MP3 files) and BOOKIRO_TEST_FEED_FILE (a local file holding a feed URL). These opt into muted playback and real feed requests. Keep logs private.

The Linux code uses the MIT license. The Bookiro icon and logo from Android are separate brand assets. See [LICENSE](LICENSE). The [Android project](https://github.com/trollieske/bookiro) is separate.
