#include "mavlink_dialect.hpp"

#include "mavlink_message_table.hpp"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <iterator>
#include <string>
#include <vector>

namespace spectra::px4
{

namespace
{

using mavlink_table::k_fields;
using mavlink_table::k_messages;

// What the decoder relies on: sorted ids, field ranges inside the table, and no
// field that reaches behind the payload.
constexpr bool table_is_consistent()
{
    size_t next_field = 0;
    for (size_t i = 0; i < std::size(k_messages); ++i)
    {
        const MavMessageDef& m = k_messages[i];
        if (i > 0 && k_messages[i - 1].id >= m.id)
            return false;
        if (m.first_field != next_field || m.min_len > m.max_len)
            return false;
        if (m.instance_field != MAV_NO_INSTANCE && m.instance_field >= m.field_count)
            return false;
        next_field += m.field_count;
        if (next_field > std::size(k_fields))
            return false;
        for (size_t f = m.first_field; f < next_field; ++f)
        {
            const size_t count = k_fields[f].array_len == 0 ? 1 : k_fields[f].array_len;
            if (k_fields[f].offset + count * mav_type_size(k_fields[f].type) > m.max_len)
                return false;
        }
    }
    return next_field == std::size(k_fields);
}
static_assert(table_is_consistent());

// Value names of all messages, built on first use.
struct ValueNames
{
    std::deque<std::string>       storage;   // array element names; never moves
    std::vector<std::string_view> names;
    std::vector<size_t>           first;   // per message, plus the end

    ValueNames()
    {
        first.reserve(std::size(k_messages) + 1);
        for (const MavMessageDef& m : k_messages)
        {
            first.push_back(names.size());
            for (const MavFieldDef& f : mav_fields(m))
            {
                if (f.type == MavFieldType::Char)
                    continue;
                if (f.array_len == 0)
                {
                    names.emplace_back(f.name);
                    continue;
                }
                for (int i = 0; i < f.array_len; ++i)
                    names.emplace_back(
                        storage.emplace_back(std::string(f.name) + "[" + std::to_string(i) + "]"));
            }
        }
        first.push_back(names.size());
    }
};

}   // namespace

std::span<const MavMessageDef> mav_messages()
{
    return k_messages;
}

const MavMessageDef* find_mav_message(uint32_t id)
{
    const auto* end = std::end(k_messages);
    const auto* it  = std::lower_bound(std::begin(k_messages),
                                      end,
                                      id,
                                      [](const MavMessageDef& m, uint32_t v) { return m.id < v; });
    return it != end && it->id == id ? it : nullptr;
}

const MavMessageDef* find_mav_message(std::string_view name)
{
    const auto* end = std::end(k_messages);
    const auto* it  = std::find_if(std::begin(k_messages),
                                  end,
                                  [&](const MavMessageDef& m) { return name == m.name; });
    return it != end ? it : nullptr;
}

std::span<const MavFieldDef> mav_fields(const MavMessageDef& msg)
{
    return std::span<const MavFieldDef>(k_fields).subspan(msg.first_field, msg.field_count);
}

std::span<const std::string_view> mav_value_names(const MavMessageDef& msg)
{
    static const ValueNames all;
    const auto              i = static_cast<size_t>(&msg - std::begin(k_messages));
    return std::span<const std::string_view>(all.names).subspan(all.first[i],
                                                                all.first[i + 1] - all.first[i]);
}

std::string_view mav_value_unit(const MavMessageDef& msg, std::string_view value_name)
{
    const std::string_view field = value_name.substr(0, value_name.find('['));
    for (const MavFieldDef& f : mav_fields(msg))
        if (field == f.name)
            return f.unit;
    return {};
}

bool mav_value_is_whole(const MavMessageDef& msg, std::string_view value_name)
{
    const std::string_view field = value_name.substr(0, value_name.find('['));
    for (const MavFieldDef& f : mav_fields(msg))
        if (field == f.name)
            return f.type != MavFieldType::F32 && f.type != MavFieldType::F64 && f.scale == 1.0;
    return false;
}

}   // namespace spectra::px4
