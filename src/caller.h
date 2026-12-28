#pragma once
#include <QByteArray>

// The two FFmpeg calls src/caller.cpp needs. Only pointers are passed along and
// nothing in them is read, so it doesn't matter which FFmpeg it is.
struct Caller {
    int (*open)(void **, const char *, const void *, void **) = nullptr;
    int (*set)(void **, const char *, const char *, int) = nullptr;

    int operator()(const QByteArray &name, void **context, const char *url, const void *format, void **options) const {
        if (!open) return -38; // AVERROR(ENOSYS)
        const bool online = url && (qstrnicmp(url, "http://", 7) == 0 || qstrnicmp(url, "https://", 8) == 0);
        if (set && options && online) set(options, "user_agent", name.constData(), 0);
        return open(context, url, format, options);
    }
};
