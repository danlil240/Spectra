#include "wayland_tab_drag.hpp"

#if defined(__linux__) && defined(SPECTRA_USE_GLFW) && __has_include(<wayland-client.h>)
    #define GLFW_INCLUDE_NONE
    #include <GLFW/glfw3.h>
    #include <wayland-client-core.h>
    #include <wayland-version.h>
    // GLFW 3.4 is the first that picks Wayland or X11 when it starts, and
    // libwayland 1.20 the first with wl_proxy_marshal_flags().
    #if (GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)) \
        && (WAYLAND_VERSION_MAJOR > 1 || WAYLAND_VERSION_MINOR >= 20)
        #define SPECTRA_WAYLAND_TAB_DRAG 1
    #endif
#endif

#ifdef SPECTRA_WAYLAND_TAB_DRAG

    #include <cmath>
    #include <cstdint>
    #include <dlfcn.h>
    #include <string_view>
    #include <type_traits>

namespace
{

// libwayland-client, as GLFW loads it: at run time, so Spectra also starts
// where there is none.
struct WaylandLibrary
{
    decltype(&wl_proxy_marshal_flags) marshal_flags = nullptr;
    decltype(&wl_proxy_add_listener)  add_listener  = nullptr;
    decltype(&wl_proxy_get_version)   get_version   = nullptr;
    decltype(&wl_proxy_destroy)       destroy       = nullptr;
    const wl_interface*               registry      = nullptr;
    const wl_interface*               callback      = nullptr;
    const wl_interface*               seat          = nullptr;
    const wl_interface*               pointer       = nullptr;
    const wl_interface*               subcompositor = nullptr;
    const wl_interface*               subsurface    = nullptr;

    bool load()
    {
        void* lib = ::dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
        if (!lib)
            return false;
        bool       ok  = true;
        const auto get = [&](auto& into, const char* name)
        {
            into = reinterpret_cast<std::remove_reference_t<decltype(into)>>(::dlsym(lib, name));
            ok   = ok && into;
        };
        get(marshal_flags, "wl_proxy_marshal_flags");
        get(add_listener, "wl_proxy_add_listener");
        get(get_version, "wl_proxy_get_version");
        get(destroy, "wl_proxy_destroy");
        get(registry, "wl_registry_interface");
        get(callback, "wl_callback_interface");
        get(seat, "wl_seat_interface");
        get(pointer, "wl_pointer_interface");
        get(subcompositor, "wl_subcompositor_interface");
        get(subsurface, "wl_subsurface_interface");
        ::dlclose(lib);
        return ok;
    }
};
WaylandLibrary g_wl;

}   // namespace

    // The inline functions of the protocol header go through these.  Those that
    // make objects need the interfaces by name, which would link the library:
    // make() instead.
    #define wl_proxy_marshal_flags (*g_wl.marshal_flags)
    #define wl_proxy_add_listener  (*g_wl.add_listener)
    #define wl_proxy_get_version   (*g_wl.get_version)
    #define wl_proxy_destroy       (*g_wl.destroy)
    #include <wayland-client-protocol.h>

    #define GLFW_EXPOSE_NATIVE_WAYLAND
    #include <GLFW/glfw3native.h>

// Weak: a GLFW built without Wayland does not have them.
extern "C"
{
    __attribute__((weak)) wl_display* glfwGetWaylandDisplay(void);
    __attribute__((weak)) wl_surface* glfwGetWaylandWindow(GLFWwindow* window);
}

namespace spectra::platform
{
namespace
{

constexpr uint32_t BUTTON_LEFT = 0x110;   // BTN_LEFT of linux/input-event-codes.h

template <typename T>
wl_proxy* proxy(T* object)
{
    return reinterpret_cast<wl_proxy*>(object);
}

template <typename T>
void drop(T*& object)
{
    if (object)
        wl_proxy_destroy(proxy(object));
    object = nullptr;
}

// A request that makes an object of the parent's version.
template <typename T, typename Parent, typename... Args>
T* make(Parent* parent, uint32_t opcode, const wl_interface* type, Args... args)
{
    return reinterpret_cast<T*>(wl_proxy_marshal_flags(proxy(parent),
                                                       opcode,
                                                       type,
                                                       wl_proxy_get_version(proxy(parent)),
                                                       0,
                                                       nullptr,
                                                       args...));
}

class Drag final : public WaylandTabDrag
{
   public:
    explicit Drag(wl_display* display) : display_(display)
    {
        // Answered while GLFW polls events, as everything here.
        registry_ = make<wl_registry>(display_, WL_DISPLAY_GET_REGISTRY, g_wl.registry);
        static const wl_registry_listener listener = {
            [](void* self, wl_registry*, uint32_t name, const char* type, uint32_t)
            { static_cast<Drag*>(self)->found(name, type); },
            [](void*, wl_registry*, uint32_t) {}};
        if (registry_)
            wl_registry_add_listener(registry_, &listener, this);
    }

    ~Drag() override
    {
        hide_card();
        drop(answer_);
        drop(pointer_);
        drop(seat_);
        drop(subcompositor_);
        drop(registry_);
    }

    void set_dragging(bool dragging) override
    {
        dragging_ = dragging;
        if (!dragging && answer_)
            let_go();
    }

    bool left_button_down() const override { return down_; }

    bool cursor_in(GLFWwindow* window, double& x, double& y) const override
    {
        if (!cursor_surface_ || surface_of(window) != cursor_surface_)
            return false;
        x = cursor_x_;
        y = cursor_y_;
        return true;
    }

    bool cursor_from_pressed(GLFWwindow* window, double& x, double& y) const override
    {
        if (!pressed_ || surface_of(window) != pressed_)
            return false;
        x = pressed_x_;
        y = pressed_y_;
        return true;
    }

    bool show_card(GLFWwindow* card, int hold_x, int hold_y) override
    {
        hide_card();
        wl_surface* surface = surface_of(card);
        if (!surface || !pressed_ || !down_ || !subcompositor_)
            return false;
        // Without libdecor GLFW does not say which part of its surfaces is the
        // window: the desktop takes them all, and the card would resize it.
        void* libdecor = ::dlopen("libdecor-0.so.0", RTLD_LAZY | RTLD_LOCAL | RTLD_NOLOAD);
        if (!libdecor)
            return false;
        ::dlclose(libdecor);

        part_ = make<wl_subsurface>(subcompositor_,
                                    WL_SUBCOMPOSITOR_GET_SUBSURFACE,
                                    g_wl.subsurface,
                                    surface,
                                    pressed_);
        if (!part_)
            return false;
        wl_subsurface_set_desync(part_);   // its frames do not wait for the window's
        card_      = surface;
        parent_    = pressed_;
        used_card_ = card_;
        used_in_   = parent_;
        hold_x_    = hold_x;
        hold_y_    = hold_y;
        place_card();
        return true;
    }

    void hide_card() override
    {
        if (!part_)
            return;
        // Without its picture, which would be the first thing on the next card.
        wl_surface_attach(card_, nullptr, 0, 0);
        wl_surface_commit(card_);
        wl_subsurface_destroy(part_);
        part_   = nullptr;
        card_   = nullptr;
        parent_ = nullptr;
    }

    bool card_shown() const override { return part_ != nullptr; }

    bool can_show(GLFWwindow* card) const override
    {
        return surface_of(card) != used_card_ || pressed_ == used_in_;
    }

    void forget(GLFWwindow* window) override
    {
        wl_surface* surface = surface_of(window);
        if (!surface)
            return;
        if (surface == parent_ || surface == card_)
            hide_card();
        if (surface == used_card_)
            used_card_ = nullptr;
        if (surface == used_in_)   // another window can get its address
            used_in_ = nullptr;
        if (surface == pressed_)
            pressed_ = nullptr;
        if (surface == cursor_surface_)
            cursor_surface_ = nullptr;
    }

   private:
    static wl_surface* surface_of(GLFWwindow* window)
    {
        return window ? glfwGetWaylandWindow(window) : nullptr;
    }

    void place_card()
    {
        wl_subsurface_set_position(part_,
                                   static_cast<int>(std::lround(pressed_x_)) - hold_x_,
                                   static_cast<int>(std::lround(pressed_y_)) - hold_y_);
        wl_surface_commit(parent_);   // the place counts from here
    }

    void found(uint32_t name, std::string_view type)
    {
        const auto bind = [&]<typename T>(T*& object, const wl_interface* interface)
        {
            if (object || type != interface->name)
                return;
            object = reinterpret_cast<T*>(wl_proxy_marshal_flags(proxy(registry_),
                                                                 WL_REGISTRY_BIND,
                                                                 interface,
                                                                 1,
                                                                 0,
                                                                 name,
                                                                 interface->name,
                                                                 1,
                                                                 nullptr));
        };
        bind(subcompositor_, g_wl.subcompositor);
        if (seat_)
            return;
        bind(seat_, g_wl.seat);
        static const wl_seat_listener listener = {
            [](void* self, wl_seat*, uint32_t can)
            { static_cast<Drag*>(self)->mouse((can & WL_SEAT_CAPABILITY_POINTER) != 0); },
            [](void*, wl_seat*, const char*) {}};
        if (seat_)
            wl_seat_add_listener(seat_, &listener, this);
    }

    void mouse(bool there)
    {
        if (!there)
        {
            drop(pointer_);
            cursor_surface_ = nullptr;
            if (down_)   // unplugged: its release will not come
                let_go();
        }
        if (!there || pointer_)
            return;
        pointer_ = make<wl_pointer>(seat_, WL_SEAT_GET_POINTER, g_wl.pointer);
        // Version 1, as the seat, has only these events.
        static const wl_pointer_listener listener = []
        {
            wl_pointer_listener l{};
            l.enter = [](void* self,
                         wl_pointer*,
                         uint32_t,
                         wl_surface* surface,
                         wl_fixed_t  x,
                         wl_fixed_t  y) { static_cast<Drag*>(self)->over(surface, x, y); };
            l.leave = [](void* self, wl_pointer*, uint32_t, wl_surface*)
            { static_cast<Drag*>(self)->cursor_surface_ = nullptr; };
            l.motion = [](void* self, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y)
            {
                auto& drag = *static_cast<Drag*>(self);
                drag.over(drag.cursor_surface_, x, y);
            };
            l.button =
                [](void* self, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state)
            {
                if (button == BUTTON_LEFT)
                    static_cast<Drag*>(self)->left_button(state == WL_POINTER_BUTTON_STATE_PRESSED);
            };
            l.axis = [](void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {};
            return l;
        }();
        if (pointer_)
            wl_pointer_add_listener(pointer_, &listener, this);
    }

    void over(wl_surface* surface, wl_fixed_t x, wl_fixed_t y)
    {
        cursor_surface_ = surface;
        cursor_x_       = wl_fixed_to_double(x);
        cursor_y_       = wl_fixed_to_double(y);
        if (!surface || surface != pressed_ || answer_)
            return;
        pressed_x_ = cursor_x_;
        pressed_y_ = cursor_y_;
        if (part_)
            place_card();
    }

    void left_button(bool down)
    {
        if (answer_)   // pressed again meanwhile
            let_go();
        if (down)
        {
            down_      = true;
            pressed_   = cursor_surface_;
            pressed_x_ = cursor_x_;
            pressed_y_ = cursor_y_;
            return;
        }
        // Only now the desktop looks what is under the cursor, and tells the
        // window there.
        if (dragging_)
            ask(ROUND_TRIPS);
        else
            let_go();
    }

    // Events sent before the answer are here before it.
    void ask(int times)
    {
        asks_left_ = times - 1;
        answer_    = make<wl_callback>(display_, WL_DISPLAY_SYNC, g_wl.callback);
        static const wl_callback_listener listener = {[](void* self, wl_callback*, uint32_t)
                                                      {
                                                          auto& drag = *static_cast<Drag*>(self);
                                                          drop(drag.answer_);
                                                          if (drag.asks_left_ > 0)
                                                              drag.ask(drag.asks_left_);
                                                          else
                                                              drag.let_go();
                                                      }};
        if (answer_)
            wl_callback_add_listener(answer_, &listener, this);
        else
            let_go();
    }

    void let_go()
    {
        drop(answer_);
        down_ = false;
        if (on_released)
            on_released();
    }

    static constexpr int ROUND_TRIPS = 2;

    wl_display*       display_       = nullptr;
    wl_registry*      registry_      = nullptr;
    wl_seat*          seat_          = nullptr;
    wl_pointer*       pointer_       = nullptr;
    wl_subcompositor* subcompositor_ = nullptr;

    // The mouse
    wl_surface* cursor_surface_ = nullptr;   // null: over none of our windows
    double      cursor_x_       = 0.0;
    double      cursor_y_       = 0.0;
    wl_surface* pressed_        = nullptr;
    double      pressed_x_      = 0.0;
    double      pressed_y_      = 0.0;
    bool        down_           = false;

    bool         dragging_  = false;
    wl_callback* answer_    = nullptr;   // set: let go, and waiting for what is there
    int          asks_left_ = 0;

    // The card
    wl_subsurface* part_      = nullptr;
    wl_surface*    card_      = nullptr;
    wl_surface*    parent_    = nullptr;
    wl_surface*    used_card_ = nullptr;   // the last card, and the window it was in
    wl_surface*    used_in_   = nullptr;
    int            hold_x_    = 0;
    int            hold_y_    = 0;
};

}   // namespace

std::unique_ptr<WaylandTabDrag> WaylandTabDrag::connect()
{
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND || !glfwGetWaylandDisplay
        || !glfwGetWaylandWindow)
        return nullptr;
    wl_display* display = glfwGetWaylandDisplay();
    if (!display || !g_wl.load())
        return nullptr;
    return std::make_unique<Drag>(display);
}

}   // namespace spectra::platform

#else

namespace spectra::platform
{

std::unique_ptr<WaylandTabDrag> WaylandTabDrag::connect()
{
    return nullptr;
}

}   // namespace spectra::platform

#endif
