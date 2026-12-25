#pragma once

// MavlinkLive — live MAVLink telemetry in the main app.
//
// Holds the MAVLink connections of a window (each one a Px4Bridge: UDP, TCP or
// a serial port, reopened by itself when it breaks) and the plots fed from
// them.  A field of a channel ("ATTITUDE" → "roll") becomes a line series on
// any axes; once per frame update() appends what arrived since, on the
// bridge's time base (seconds since the connection started, double precision),
// and breaks the line where the samples stopped (see LiveGapDetector) instead
// of drawing it across a lost link.  New live axes follow the newest data
// (Axes::presented_buffer) until the user pans or zooms.
//
// Series are recognised by Series::instance_id() (never reused) and only
// touched when a live figure holds them, so removing a series or closing a
// figure needs no notification.
//
// Nothing is sent unless the user turns on the ground-station heartbeat of a
// connection (see Px4Bridge::set_send_heartbeat()).

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "data/live_gap.hpp"
#include "adapters/px4/mavlink/px4_bridge.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
class Series;
}   // namespace spectra

namespace spectra::ui::live
{

class MavlinkLive
{
   public:
    struct Connection
    {
        uint32_t                        id = 0;
        std::string                     link;   // the connection string
        std::unique_ptr<px4::Px4Bridge> bridge;

        // The panel's "Message rate" form.
        struct RateForm
        {
            uint16_t target             = 0;    // system << 8 | component
            uint32_t message            = 30;   // ATTITUDE
            float    hz                 = 10.0f;
            double   stop_confirm_until = 0.0;
        } rate_form;
    };

    // What a connection is doing, for the sidebar and the panel.
    enum class LinkState
    {
        Stopped,      // not started, or stopped by the user
        Connecting,   // opening the link (retried until it works)
        Waiting,      // open, no frame yet
        Receiving,
        LinkLost,   // frames stopped for Px4Bridge::kLinkTimeoutS
    };

    MavlinkLive();
    ~MavlinkLive();
    MavlinkLive(const MavlinkLive&)            = delete;
    MavlinkLive& operator=(const MavlinkLive&) = delete;

    // ─── Connections ─────────────────────────────────────────────────────

    // Parses `link` (udp://:14540, udpout://HOST:PORT, tcp://HOST:PORT,
    // serial://DEVICE:BAUD) and starts a connection.  Returns its id, or 0 with
    // `error` set.
    uint32_t connect(const std::string& link, std::string& error);
    // The same without starting it (tests feed frames through the bridge).
    uint32_t add(const std::string& link, std::string& error);
    // Called on a receive thread when data for a plotted field came; the window
    // draws a new frame then.  For the connections added after it.
    void set_wake(std::function<void()> wake) { wake_ = std::move(wake); }

    bool start(uint32_t id, std::string& error);
    void stop(uint32_t id);
    // Stops and forgets a connection; its plotted series keep their data.
    bool remove(uint32_t id);

    const std::vector<std::unique_ptr<Connection>>& connections() const { return connections_; }
    Connection*                                     find(uint32_t id);
    const Connection*                               find(uint32_t id) const;

    static LinkState link_state(const Connection& c);
    // "120 msg/s, 0.2% lost", "link lost 5 s ago", "no messages yet (3 s)", the error.
    static std::string status_text(const Connection& c);
    // What to try on an open link that has received nothing for 5 s; else empty.
    static std::string silence_hint(const Connection& c);

    // ─── Channels ────────────────────────────────────────────────────────

    // Channel names ("ATTITUDE", "ATTITUDE@2:1"), sorted.
    static std::vector<std::string> channels(const Connection& c);
    // Numeric fields of a channel, from its latest message.
    static std::vector<std::string> channel_fields(const Connection& c, const std::string& channel);

    // ─── Plotting ────────────────────────────────────────────────────────

    // Adds field `field` of `channel` to `ax` as a live line, with the history
    // the bridge still holds.  A first series sets the X label and makes the
    // axes follow new data over view_seconds(), from 0 on until that is full.  Null with `error`
    // set when the connection or the channel does not exist.
    LineSeries* plot(uint32_t           id,
                     const std::string& channel,
                     const std::string& field,
                     Axes&              ax,
                     std::string&       error);

    // The same for a field that may not be there yet (a saved layout): the line
    // stays empty until a connection receives `channel`.  `label` empty: the
    // default; the samples are multiplied by `scale`.
    LineSeries& plot_when_received(const std::string& channel,
                                   const std::string& field,
                                   Axes&              ax,
                                   const std::string& label = {},
                                   double             scale = 1.0);

    struct LiveField
    {
        std::string channel;
        std::string field;
        double      scale{1.0};
    };
    // What a series shows; nullopt when it is not a live one.
    std::optional<LiveField> live_field(const Series& s) const;

    // Once per frame for the figure on screen: appends new samples to its live
    // series and drops those older than history_seconds().  Returns the number
    // of samples appended.
    size_t update(Figure& figure);

    // Once per pass of the main loop, also while the window is idle and does
    // not draw: update() for every figure of the window, so a figure in a tab
    // that is not shown keeps its history (the bridge holds less than a live
    // series does).  @p shown are the figures on screen.  True when the window
    // must be drawn again: samples were appended to a shown figure, a
    // connection changed state, or the panel is open on a connection and its
    // numbers are due (2 Hz).
    bool tick(std::span<Figure* const> figures, std::span<Figure* const> shown);
    // Every figure is shown.
    bool tick(std::span<Figure* const> figures) { return tick(figures, figures); }

    // Live series being fed (some may belong to figures not on screen).
    size_t feed_count() const { return feeds_.size(); }

    // Width of the followed X window of new live axes (default 30 s), and how
    // much a live series keeps (default 600 s).
    double view_seconds() const { return view_s_; }
    void   set_view_seconds(double s) { view_s_ = s; }
    // Holds the X window of every live axes where it is; the samples keep
    // coming.  Off again: they follow the newest data.  Taken over by tick().
    // What was there when the pause began stays: a paused series keeps up to
    // paused_history_seconds() (default an hour) and is cut back afterwards.
    bool   paused() const { return paused_; }
    void   set_paused(bool on) { paused_ = on; }
    double history_seconds() const { return history_s_; }
    void   set_history_seconds(double s) { history_s_ = s; }
    double paused_history_seconds() const { return paused_history_s_; }
    void   set_paused_history_seconds(double s) { paused_history_s_ = s; }

    // What connections made from now on may send (see Px4Bridge): a ground
    // station heartbeat (default no) and message rate requests (default yes).
    void set_default_send_heartbeat(bool on) { send_heartbeat_ = on; }
    void set_default_rate_requests(bool on) { rate_requests_ = on; }
    bool default_send_heartbeat() const { return send_heartbeat_; }
    bool default_rate_requests() const { return rate_requests_; }

    // ─── UI ──────────────────────────────────────────────────────────────

    bool is_visible() const { return visible_; }
    void set_visible(bool v) { visible_ = v; }
    // The connection string field of the panel (default udp://:14540).
    const char*        link_text() const { return link_buf_; }
    void               set_link_text(const std::string& text);
    const std::string& status() const { return status_; }
    bool               status_is_error() const { return status_error_; }

    // Draws the MAVLink panel (connect, connections, channels).  No-op without
    // SPECTRA_USE_IMGUI.
    void draw();

    // Plots a field the user double-clicked in the panel (an empty field: the
    // whole channel); with Shift into a new subplot.  Without it the panel only shows the
    // values.
    using PlotFn = std::function<void(uint32_t           connection,
                                      const std::string& channel,
                                      const std::string& field,
                                      bool               new_subplot)>;
    void set_plot_request(PlotFn fn) { plot_request_ = std::move(fn); }

   private:
    void draw_connection(Connection& c, uint32_t& to_remove);
    void draw_rate_form(Connection& c, const std::vector<px4::TelemetryChannelInfo>& channels);
    void draw_channels(Connection& c, const std::vector<px4::TelemetryChannelInfo>& channels);
    void draw_channel(Connection& c, const px4::TelemetryChannelInfo& channel);
    // What the panel says about a link that could not be opened.
    static std::string link_error(const std::string& link, const std::string& error);
    // Moves the live axes to paused() and view_seconds() when those changed.
    bool apply_view(std::span<Figure* const> figures);

    struct Feed
    {
        uint32_t        connection = 0;   // 0: the first that receives the channel
        std::string     channel;
        std::string     field;
        double          scale  = 1.0;
        uint64_t        cursor = 0;
        LiveGapDetector gap;
        double          last_t   = 0.0;
        bool            has_last = false;
        // Where the line is, to know it again when an undone one comes back.
        uint64_t figure = 0;   // Figure::instance_id()
        uint64_t node   = 0;   // Series::node_id()
    };

    // Appends the samples of `feed` that arrived since its cursor.
    size_t pump(Series& s, Feed& feed);
    // The feed of `s`; one that comes back through redo (or a move to another plot) gets
    // the feed it had.  Null when it is not a live one.
    Feed* feed_of(const Figure& figure, const Series& s);
    // Puts the feeds of series that are gone aside.
    void put_dead_feeds_aside();
    // Lets the followed window of `ax` start at 0 until the data fills it.
    void place_window(Axes& ax) const;
    void set_status(std::string text, bool error);

    std::vector<std::unique_ptr<Connection>> connections_;
    uint32_t                                 next_id_ = 1;
    std::function<void()>                    wake_;
    std::unordered_map<uint64_t, Feed>       feeds_;    // Series::instance_id()
    std::vector<Feed>                        undone_;   // of lines that are gone, newest last
    std::vector<px4::TelemetryMessage>       scratch_;
    std::vector<LinkState>                   last_states_;   // seen by tick()
    std::chrono::steady_clock::time_point    last_refresh_{};
    double                                   view_s_           = 30.0;
    double                                   history_s_        = 600.0;
    double                                   paused_history_s_ = 3600.0;
    bool                                     paused_           = false;
    bool                                     pause_full_       = false;   // said so in status_
    bool                                     applied_paused_   = false;
    double                                   applied_view_s_   = 30.0;
    PlotFn                                   plot_request_;
    char                                     channel_filter_[64] = {};
    char                                     message_filter_[64] = {};
    bool                                     send_heartbeat_     = false;
    bool                                     rate_requests_      = true;

    bool        visible_ = false;
    char        link_buf_[256];
    std::string status_;
    bool        status_error_ = false;
};

}   // namespace spectra::ui::live
