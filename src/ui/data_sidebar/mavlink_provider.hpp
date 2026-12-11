// mavlink_provider.hpp — Data sidebar adapter for live MAVLink connections.
//
//   MAVLink  →  connection ("udp://:14540")  →  channel ("ATTITUDE")  →  field
//
// The connections and their plots live in ui::live::MavlinkLive (one per
// window); this lists them, starts and stops them, and plots their fields.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ui/data_sidebar/data_provider.hpp"

namespace spectra::ui::live
{
class MavlinkLive;
}

namespace spectra::ui::data_sidebar
{

class MavlinkProvider final : public DataProvider
{
   public:
    explicit MavlinkProvider(live::MavlinkLive* live) : live_(live) {}

    std::string_view id() const override { return "mavlink"; }
    std::string_view title() const override { return "MAVLink"; }
    Icon             icon() const override { return Icon::Link; }

    void       list_sources(std::vector<DataSource>& out) override;
    PlotResult plot_field(uint64_t source_key, uint64_t field_key, const PlotTarget& t) override;
    bool       set_source_running(uint64_t source_key, bool run) override;
    bool       supports_close() const override { return true; }
    bool       close_source(uint64_t source_key) override;

    std::string open_label() const override { return "Connect MAVLink..."; }
    void        open() override;
    std::string details_label() const override { return "Show MAVLink Panel"; }
    void        open_details() override { open(); }
    std::string empty_hint() const override;

    // Key of a field (stable while its connection exists).
    static uint64_t key_for(const std::string& channel, const std::string& field);

   private:
    live::MavlinkLive* live_ = nullptr;
    // field key → (channel, field), per connection id.
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, std::pair<std::string, std::string>>>
        fields_;
};

}   // namespace spectra::ui::data_sidebar
