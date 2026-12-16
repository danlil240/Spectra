#include "x11_clipboard.hpp"

#include <spectra/logger.hpp>

#if defined(__linux__) && !defined(__EMSCRIPTEN__) && __has_include(<X11/Xlib.h>)
    #define SPECTRA_X11_CLIPBOARD 1
#else
    #define SPECTRA_X11_CLIPBOARD 0
#endif

#if SPECTRA_X11_CLIPBOARD
    #include <X11/Xatom.h>
    #include <X11/Xlib.h>
    #include <dlfcn.h>
    #include <poll.h>
    #include <unistd.h>

    #include <algorithm>
    #include <atomic>
    #include <chrono>
    #include <cstdlib>
    #include <mutex>
    #include <iterator>
    #include <thread>
    #include <type_traits>
    #include <vector>
#endif

namespace spectra::platform
{

#if SPECTRA_X11_CLIPBOARD

namespace
{

// libX11 is loaded at run time (as GLFW does), so the build needs only the
// headers and a Wayland-only system still runs.
struct XlibApi
{
    void* lib = nullptr;

    Display* (*OpenDisplay)(const char*)                   = nullptr;
    int (*CloseDisplay)(Display*)                          = nullptr;
    Atom (*InternAtom)(Display*, const char*, Bool)        = nullptr;
    Window (*DefaultRoot)(Display*)                        = nullptr;
    Window (*CreateSimpleWindow)(Display*,
                                 Window,
                                 int,
                                 int,
                                 unsigned int,
                                 unsigned int,
                                 unsigned int,
                                 unsigned long,
                                 unsigned long)            = nullptr;
    int (*DestroyWindow)(Display*, Window)                 = nullptr;
    int (*SetSelectionOwner)(Display*, Atom, Window, Time) = nullptr;
    Window (*GetSelectionOwner)(Display*, Atom)            = nullptr;
    int (*SelectInput)(Display*, Window, long)             = nullptr;
    int (*ChangeProperty)(Display*, Window, Atom, Atom, int, int, const unsigned char*, int) =
        nullptr;
    Status (*SendEvent)(Display*, Window, Bool, long, XEvent*) = nullptr;
    int (*Flush)(Display*)                                     = nullptr;
    int (*Pending)(Display*)                                   = nullptr;
    int (*NextEvent)(Display*, XEvent*)                        = nullptr;
    int (*ConnectionNo)(Display*)                              = nullptr;
    XErrorHandler (*SetErrorHandler)(XErrorHandler)            = nullptr;

    bool load()
    {
        lib = ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
        if (!lib)
            lib = ::dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
        if (!lib)
            return false;
        bool ok   = true;
        auto bind = [&](auto& fn, const char* name)
        {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(::dlsym(lib, name));
            ok = ok && fn != nullptr;
        };
        bind(OpenDisplay, "XOpenDisplay");
        bind(CloseDisplay, "XCloseDisplay");
        bind(InternAtom, "XInternAtom");
        bind(DefaultRoot, "XDefaultRootWindow");
        bind(CreateSimpleWindow, "XCreateSimpleWindow");
        bind(DestroyWindow, "XDestroyWindow");
        bind(SetSelectionOwner, "XSetSelectionOwner");
        bind(GetSelectionOwner, "XGetSelectionOwner");
        bind(SelectInput, "XSelectInput");
        bind(ChangeProperty, "XChangeProperty");
        bind(SendEvent, "XSendEvent");
        bind(Flush, "XFlush");
        bind(Pending, "XPending");
        bind(NextEvent, "XNextEvent");
        bind(ConnectionNo, "XConnectionNumber");
        bind(SetErrorHandler, "XSetErrorHandler");
        return ok;
    }
};

XlibApi* xlib()
{
    static XlibApi api;
    static bool    loaded = api.load();
    return loaded ? &api : nullptr;
}

// Errors on the server's own connection (mostly BadWindow when a requestor
// closes mid-transfer) are ignored; Xlib's default handler would exit.  Errors
// of other connections go to the handler that was installed before.
std::atomic<Display*> g_server_display{nullptr};
XErrorHandler         g_prev_error_handler = nullptr;

int server_error_handler(Display* display, XErrorEvent* event)
{
    if (display == g_server_display.load())
        return 0;
    return g_prev_error_handler ? g_prev_error_handler(display, event) : 0;
}

class Server
{
   public:
    ~Server() { stop(); }

    // What the selection holds: text (offered as UTF8_STRING and friends) or
    // a PNG image (offered as image/png).
    struct Payload
    {
        std::string data;
        bool        png = false;
    };

    bool serve(Payload payload)
    {
        std::lock_guard lock(mutex_);
        stop_locked();

        XlibApi* x = xlib();
        if (!x)
            return false;
        Display* dpy = x->OpenDisplay(nullptr);
        if (!dpy)
            return false;

        // Errors of this connection are ours to ignore from the first request
        // until after XCloseDisplay: Xlib's default handler calls exit().
        static std::once_flag handler_once;
        std::call_once(handler_once,
                       [x] { g_prev_error_handler = x->SetErrorHandler(server_error_handler); });
        g_server_display.store(dpy);
        auto close_display = [x, dpy]()
        {
            x->CloseDisplay(dpy);
            g_server_display.store(nullptr);
        };

        atoms_.clipboard  = x->InternAtom(dpy, "CLIPBOARD", False);
        atoms_.targets    = x->InternAtom(dpy, "TARGETS", False);
        atoms_.utf8       = x->InternAtom(dpy, "UTF8_STRING", False);
        atoms_.text       = x->InternAtom(dpy, "TEXT", False);
        atoms_.mime_utf8  = x->InternAtom(dpy, "text/plain;charset=utf-8", False);
        atoms_.mime_plain = x->InternAtom(dpy, "text/plain", False);
        atoms_.incr       = x->InternAtom(dpy, "INCR", False);
        atoms_.png        = x->InternAtom(dpy, "image/png", False);
        const Window root = x->DefaultRoot(dpy);
        const Window win  = x->CreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
        x->SelectInput(dpy, win, PropertyChangeMask);
        x->SetSelectionOwner(dpy, atoms_.clipboard, win, CurrentTime);
        if (x->GetSelectionOwner(dpy, atoms_.clipboard) != win)
        {
            x->DestroyWindow(dpy, win);
            close_display();
            SPECTRA_LOG_WARN("clipboard", "Could not take the X11 clipboard selection");
            return false;
        }
        x->Flush(dpy);

        if (::pipe(wake_) != 0)
        {
            x->DestroyWindow(dpy, win);
            close_display();
            return false;
        }
        active_.store(true);
        stop_requested_.store(false);
        thread_ = std::thread([this, dpy, win, p = std::move(payload)]() mutable
                              { run(dpy, win, std::move(p)); });
        return true;
    }

    void stop()
    {
        std::lock_guard lock(mutex_);
        stop_locked();
    }

    bool active() const { return active_.load(); }

   private:
    struct Atoms
    {
        Atom clipboard  = 0;
        Atom targets    = 0;
        Atom utf8       = 0;
        Atom text       = 0;
        Atom mime_utf8  = 0;
        Atom mime_plain = 0;
        Atom incr       = 0;
        Atom png        = 0;
    };

    struct Transfer
    {
        Window                                requestor = 0;
        Atom                                  property  = 0;
        Atom                                  type      = 0;
        size_t                                offset    = 0;
        bool                                  finished  = false;   // zero-length end sent
        std::chrono::steady_clock::time_point last_progress{};
    };

    void stop_locked()
    {
        if (!thread_.joinable())
            return;
        stop_requested_.store(true);
        const char                     byte = 1;
        [[maybe_unused]] const ssize_t n    = ::write(wake_[1], &byte, 1);
        thread_.join();
        ::close(wake_[0]);
        ::close(wake_[1]);
        wake_[0] = wake_[1] = -1;
    }

    bool is_text_target(Atom target) const
    {
        return target == atoms_.utf8 || target == XA_STRING || target == atoms_.text
               || target == atoms_.mime_utf8 || target == atoms_.mime_plain;
    }

    void run(Display* dpy, Window win, Payload payload)
    {
        XlibApi*              x = xlib();
        std::vector<Transfer> transfers;
        bool                  owner = true;
        const int             xfd   = x->ConnectionNo(dpy);

        while (!stop_requested_.load())
        {
            while (x->Pending(dpy) > 0)
            {
                XEvent ev;
                x->NextEvent(dpy, &ev);
                if (ev.type == SelectionClear && ev.xselectionclear.window == win
                    && ev.xselectionclear.selection == atoms_.clipboard)
                {
                    owner = false;
                }
                else if (ev.type == SelectionRequest && owner)
                {
                    answer(dpy, ev.xselectionrequest, payload, transfers);
                }
                else if (ev.type == PropertyNotify && ev.xproperty.state == PropertyDelete)
                {
                    continue_transfer(dpy,
                                      ev.xproperty.window,
                                      ev.xproperty.atom,
                                      payload.data,
                                      transfers);
                }
            }
            x->Flush(dpy);

            // A requestor that went away never deletes the property: drop it.
            const auto now = std::chrono::steady_clock::now();
            std::erase_if(transfers,
                          [&](const Transfer& t)
                          { return now - t.last_progress > std::chrono::seconds(30); });
            // Lost the selection: finish what is being sent, then quit.
            if (!owner && transfers.empty())
                break;

            pollfd fds[2] = {{xfd, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            ::poll(fds, 2, 1000);
        }

        // XCloseDisplay syncs: late errors (BadWindow for a requestor that
        // closed its window, e.g. from the final XSelectInput) still reach
        // server_error_handler while g_server_display names this connection.
        x->DestroyWindow(dpy, win);
        x->CloseDisplay(dpy);
        g_server_display.store(nullptr);
        active_.store(false);
    }

    void answer(Display*                      dpy,
                const XSelectionRequestEvent& req,
                const Payload&                payload,
                std::vector<Transfer>&        transfers)
    {
        const std::string& data = payload.data;
        XlibApi*           x    = xlib();
        // Obsolete clients pass None: ICCCM says to use the target as the property.
        Atom property = req.property != None ? req.property : req.target;

        if (req.selection != atoms_.clipboard)
        {
            property = None;
        }
        else if (req.target == atoms_.targets)
        {
            const Atom  text_list[]  = {atoms_.targets,
                                        atoms_.utf8,
                                        atoms_.mime_utf8,
                                        atoms_.mime_plain,
                                        atoms_.text,
                                        XA_STRING};
            const Atom  image_list[] = {atoms_.targets, atoms_.png};
            const Atom* list         = payload.png ? image_list : text_list;
            const int   count        = payload.png ? static_cast<int>(std::size(image_list))
                                                   : static_cast<int>(std::size(text_list));
            x->ChangeProperty(dpy,
                              req.requestor,
                              property,
                              XA_ATOM,
                              32,
                              PropModeReplace,
                              reinterpret_cast<const unsigned char*>(list),
                              count);
        }
        else if (payload.png ? req.target == atoms_.png : is_text_target(req.target))
        {
            const Atom type = req.target == atoms_.text ? atoms_.utf8 : req.target;
            if (data.size() <= X11_CLIPBOARD_CHUNK_BYTES)
            {
                x->ChangeProperty(dpy,
                                  req.requestor,
                                  property,
                                  type,
                                  8,
                                  PropModeReplace,
                                  reinterpret_cast<const unsigned char*>(data.data()),
                                  static_cast<int>(data.size()));
            }
            else
            {
                // INCR: announce the size; the requestor deletes the property,
                // and each delete asks for the next piece (an empty one ends it).
                x->SelectInput(dpy, req.requestor, PropertyChangeMask);
                const long size = static_cast<long>(data.size());
                x->ChangeProperty(dpy,
                                  req.requestor,
                                  property,
                                  atoms_.incr,
                                  32,
                                  PropModeReplace,
                                  reinterpret_cast<const unsigned char*>(&size),
                                  1);
                std::erase_if(transfers,
                              [&](const Transfer& t)
                              { return t.requestor == req.requestor && t.property == property; });
                Transfer t;
                t.requestor     = req.requestor;
                t.property      = property;
                t.type          = type;
                t.last_progress = std::chrono::steady_clock::now();
                transfers.push_back(t);
            }
        }
        else
        {
            property = None;   // MULTIPLE and other targets are not offered
        }

        XEvent reply{};
        reply.xselection.type      = SelectionNotify;
        reply.xselection.display   = dpy;
        reply.xselection.requestor = req.requestor;
        reply.xselection.selection = req.selection;
        reply.xselection.target    = req.target;
        reply.xselection.property  = property;
        reply.xselection.time      = req.time;
        x->SendEvent(dpy, req.requestor, False, NoEventMask, &reply);
    }

    void continue_transfer(Display*               dpy,
                           Window                 window,
                           Atom                   property,
                           const std::string&     text,
                           std::vector<Transfer>& transfers)
    {
        XlibApi* x  = xlib();
        auto     it = std::find_if(transfers.begin(),
                               transfers.end(),
                               [&](const Transfer& t)
                               { return t.requestor == window && t.property == property; });
        if (it == transfers.end())
            return;
        if (it->finished)
        {
            // The requestor took the empty piece: the transfer is done.
            x->SelectInput(dpy, window, NoEventMask);
            transfers.erase(it);
            return;
        }
        const size_t n = std::min(X11_CLIPBOARD_CHUNK_BYTES, text.size() - it->offset);
        x->ChangeProperty(dpy,
                          window,
                          property,
                          it->type,
                          8,
                          PropModeReplace,
                          reinterpret_cast<const unsigned char*>(text.data() + it->offset),
                          static_cast<int>(n));
        it->offset += n;
        it->finished      = n == 0;
        it->last_progress = std::chrono::steady_clock::now();
    }

    std::mutex        mutex_;
    std::thread       thread_;
    int               wake_[2] = {-1, -1};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> active_{false};
    Atoms             atoms_;
};

Server& server()
{
    xlib();   // constructed first, so it outlives the server at exit
    static Server s;
    return s;
}

}   // namespace

bool x11_serve_clipboard_text(std::string text)
{
    return server().serve({.data = std::move(text), .png = false});
}

bool x11_serve_clipboard_png(std::string png)
{
    return server().serve({.data = std::move(png), .png = true});
}

void x11_stop_clipboard_server()
{
    server().stop();
}

bool x11_clipboard_server_active()
{
    return server().active();
}

#else

bool x11_serve_clipboard_text(std::string)
{
    return false;
}

bool x11_serve_clipboard_png(std::string)
{
    return false;
}

void x11_stop_clipboard_server() {}

bool x11_clipboard_server_active()
{
    return false;
}

#endif

}   // namespace spectra::platform
