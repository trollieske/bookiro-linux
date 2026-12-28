#include "caller.h"
#include <QCoreApplication>
#include <dlfcn.h>

// Some podcast hosts, Buzzsprout among them, turn FFmpeg away by the name it
// gives itself, and Qt has no way to give another. So Qt's call to open an
// address comes here first, and Bookiro says who it is, as it does when it
// fetches a feed. Anything else goes straight on, as if this weren't here.
// `cmake -DBOOKIRO_STREAM_NAME=OFF` builds without it.
extern "C" __attribute__((visibility("default")))
int avformat_open_input(void **context, const char *url, const void *format, void **options) {
    // Looked up through the library that calls, so it is the FFmpeg it was made for.
    static const Caller real = [](void *from) {
        Caller found;
        const auto look = [&found](void *library) {
            if (found.open || !library) return;
            found.open = reinterpret_cast<decltype(found.open)>(dlsym(library, "avformat_open_input"));
            found.set = reinterpret_cast<decltype(found.set)>(dlsym(library, "av_dict_set"));
            if (found.open == &avformat_open_input) found.open = nullptr;
        };
        Dl_info info{};
        if (dladdr(from, &info) && info.dli_fname) look(dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD));
        // Without it nothing would play, so any that is loaded is better than none.
        look(RTLD_NEXT);
        for (int major = 58; major < 80; ++major)
            look(dlopen("libavformat.so." + QByteArray::number(major), RTLD_LAZY | RTLD_NOLOAD));
        return found;
    }(__builtin_return_address(0));
    return real("Bookiro/" + QCoreApplication::applicationVersion().toUtf8() + " (Linux; Podcast Reader)", context, url, format, options);
}
