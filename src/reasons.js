// What a media job says went wrong, in the reader's language. The worker
// speaks English. Anything unknown, such as a tool's own words, stays as it is.
function explain(text) {
    const known = [
        ["No supported files", qsTr("Found nothing Bookiro can open")],
        ["This book is protected by DRM", qsTr("This book is protected by DRM")],
        ["No readable text", qsTr("Found no text to read in this book")],
        ["No pictures in this comic", qsTr("Found no pictures in this comic")],
        ["Invalid comic image", qsTr("A picture in this comic is damaged")],
        ["PDF needs python-gobject, python-cairo and poppler-glib", qsTr("PDF needs python-gobject, python-cairo and poppler-glib")],
        ["The PDF is damaged or password protected", qsTr("The PDF is damaged or password protected")],
        ["File exceeds reader limit", qsTr("The file is too large to open")],
        ["EPUB exceeds reader limit", qsTr("The file is too large to open")],
        ["Oversized XML entities", qsTr("The file is damaged or not supported")],
        ["The file or response is damaged or not supported", qsTr("The file is damaged or not supported")],
        ["This transfer is too large", qsTr("This torrent is too large. Bookiro fetches up to 20 GB")],
        ["Not enough room for this transfer", qsTr("There is not enough room for this download")],
        ["No one is sharing this now", qsTr("No one is sharing this torrent now. Try again later")],
        ["File too large", qsTr("The file is too large to download")],
        ["The connection was lost", qsTr("The connection was lost")],
        ["This took too long and was stopped", qsTr("This took too long and was stopped")],
        ["Expected HTTP or HTTPS", qsTr("The address must start with http:// or https://")],
        ["Invalid source", qsTr("The address must start with http:// or https://")],
        ["Invalid redirect", qsTr("The server sent Bookiro to an address it can't use")],
        ["No audio enclosures", qsTr("Found no episodes at this address")],
        ["Nothing at this address", qsTr("Nothing at this address any more")],
        ["This show has no open feed", qsTr("This show can only be heard in Apple Podcasts")],
        ["No compatible OPDS entries", qsTr("Found no books in this catalog")],
        ["Invalid format", qsTr("The file is damaged or not supported")],
        ["Enter a server URL without credentials", qsTr("Leave the username and password out of the address")],
        ["Enter the address of a server", qsTr("This is not the address of a server. Try something like ftp://192.168.1.10")],
        ["The server does not answer", qsTr("The server does not answer")],
        ["The server shows another key than before", qsTr("This server shows another key than before. Remove it and add it again if you know why")],
        ["This folder holds too much. Choose one inside it", qsTr("This folder holds too much. Choose one inside it")],
        ["The name of this file can't be used", qsTr("The name of this file can't be used")],
        ["Invalid credentials", qsTr("The username or password can't be used")],
        ["No cover found", qsTr("Found no cover")],
        ["No JPEG cover", qsTr("Found no cover")],
        ["Unsupported backup", qsTr("This is not a Bookiro backup")],
        ["The backup is damaged", qsTr("The backup is damaged")],
        ["Invalid episode", qsTr("The backup is damaged")],
        ["No supported media in backup", qsTr("The backup holds nothing Bookiro can open")],
        ["Backup exceeds storage limits", qsTr("There is not enough room for this backup")],
        ["Sync folder is unavailable", qsTr("The sync folder is not available")],
        ["Name or service not known", qsTr("Found no such server. Check the address and the connection")],
        ["Temporary failure in name resolution", qsTr("No connection to the internet")],
        ["Network is unreachable", qsTr("No connection to the internet")],
        ["No route to host", qsTr("The server does not answer")],
        ["Connection refused", qsTr("The server does not answer")],
        ["timed out", qsTr("The server does not answer")]
    ];
    const exact = known.find(pair => pair[0] === text);
    if (exact)
        return exact[1];
    const shapes = [
        [/^Install (.+) to use this$/, qsTr("Install %1 to use this")],
        [/^(.+) took too long$/, qsTr("%1 took too long")],
        [/^(.+) could not read this file\. It may be damaged or protected$/, qsTr("%1 could not read this file. It may be damaged or protected")],
        [/^Unavailable file: (.+)$/, qsTr("Can't find the file: %1")],
        [/^No such file or directory: (.+)$/, qsTr("Can't find the file: %1")],
        [/^Permission denied: (.+)$/, qsTr("No access to %1")],
        [/^Only the first (\d+) files were added$/, qsTr("Only the first %1 files were added. Choose smaller folders to get the rest")],
        [/^No space left on device()/, qsTr("The disk is full")],
        [/^HTTP Error (?:404|410): .*()$/, qsTr("Nothing at this address any more")],
        [/^HTTP Error (?:401|403): .*()$/, qsTr("The server denied access")],
        [/^HTTP Error (\d+): .*$/, qsTr("The server answered with error %1")]
    ];
    for (const [shape, words] of shapes) {
        const found = shape.exec(text);
        // Not arg(), as a file name may hold a %1 too.
        if (found)
            return words.replace("%1", () => found[1]);
    }
    return text;
}
