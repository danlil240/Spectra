// One property by its name, as the state buffer set_properties() takes (see
// doc_state.hpp).  The names, types and ranges are those of the schema, read
// from its embedded binary form.

#include <cmath>
#include <cstdlib>
#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection_generated.h>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "doc/doc_state.hpp"
#include "doc_state_bfbs/doc_state_bfbs_generated.h"

namespace spectra::doc
{

namespace
{

using reflection::BaseType;

struct Bounds
{
    double lo;
    double hi;
};

std::optional<Bounds> integer_bounds(BaseType type)
{
    const auto of = [](auto v)
    {
        using L = std::numeric_limits<decltype(v)>;
        return Bounds{static_cast<double>(L::min()), static_cast<double>(L::max())};
    };
    switch (type)
    {
        case reflection::Byte:
            return of(int8_t{});
        case reflection::UByte:
        case reflection::UType:
            return of(uint8_t{});
        case reflection::Short:
            return of(int16_t{});
        case reflection::UShort:
            return of(uint16_t{});
        case reflection::Int:
            return of(int32_t{});
        case reflection::UInt:
            return of(uint32_t{});
        case reflection::Long:
            return of(int64_t{});
        case reflection::ULong:
            return Bounds{0.0, static_cast<double>(std::numeric_limits<int64_t>::max())};
        default:
            return std::nullopt;
    }
}

// The schema's `range: "lo hi"`.
std::optional<Bounds> range_of(const reflection::Field& field)
{
    const auto* attributes = field.attributes();
    const auto* range      = attributes ? attributes->LookupByKey("range") : nullptr;
    if (!range || !range->value())
        return std::nullopt;
    const char*  text = range->value()->c_str();
    char*        end  = nullptr;
    const double lo   = std::strtod(text, &end);
    if (end == text)
        return std::nullopt;
    return Bounds{lo, std::strtod(end, nullptr)};
}

void add_integer(flatbuffers::FlatBufferBuilder& fbb,
                 flatbuffers::voffset_t          at,
                 BaseType                        type,
                 int64_t                         v)
{
    switch (type)
    {
        case reflection::Bool:
        case reflection::UByte:
        case reflection::UType:
            return fbb.AddElement<uint8_t>(at, static_cast<uint8_t>(v));
        case reflection::Byte:
            return fbb.AddElement<int8_t>(at, static_cast<int8_t>(v));
        case reflection::Short:
            return fbb.AddElement<int16_t>(at, static_cast<int16_t>(v));
        case reflection::UShort:
            return fbb.AddElement<uint16_t>(at, static_cast<uint16_t>(v));
        case reflection::Int:
            return fbb.AddElement<int32_t>(at, static_cast<int32_t>(v));
        case reflection::UInt:
            return fbb.AddElement<uint32_t>(at, static_cast<uint32_t>(v));
        case reflection::Long:
            return fbb.AddElement<int64_t>(at, v);
        default:
            return fbb.AddElement<uint64_t>(at, static_cast<uint64_t>(v));
    }
}

}   // namespace

std::optional<NamedProperty> named_property(std::string_view     table,
                                            std::string_view     name,
                                            const PropertyValue& value,
                                            std::string*         why)
{
    const std::string property(name);
    const auto        fail = [&](const std::string& reason) -> std::optional<NamedProperty>
    {
        if (why)
            *why = property + ": " + reason;
        return std::nullopt;
    };

    static const reflection::Schema* schema =
        reflection::GetSchema(fb::FigureDocBinarySchema::data());
    const std::string full   = "spectra.doc.fb." + std::string(table);
    const auto*       object = schema->objects()->LookupByKey(full.c_str());
    const auto*       field  = object ? object->fields()->LookupByKey(property.c_str()) : nullptr;
    // A union's type goes with its value; it is no property of its own.
    if (!field || field->type()->base_type() == reflection::UType)
        return fail("not a property of " + std::string(table));

    const BaseType                 type  = field->type()->base_type();
    const int                      index = field->type()->index();
    const flatbuffers::voffset_t   at    = field->offset();
    flatbuffers::FlatBufferBuilder fbb(128);
    fbb.ForceDefaults(true);
    NamedProperty out;
    out.id = field->id();

    const auto finish = [&](flatbuffers::uoffset_t start) -> std::optional<NamedProperty>
    {
        fbb.Finish(flatbuffers::Offset<flatbuffers::Table>(fbb.EndTable(start)));
        out.state.assign(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
        return out;
    };

    if (std::holds_alternative<std::monostate>(value))
        return finish(fbb.StartTable());

    if (const auto* color = std::get_if<fb::Color>(&value))
    {
        for (const float c : {color->r(), color->g(), color->b(), color->a()})
            if (!(c >= 0.0f && c <= 1.0f))
                return fail("colour components are 0 to 1");
        const std::string_view target =
            type == reflection::Obj     ? schema->objects()->Get(index)->name()->string_view()
            : type == reflection::Union ? schema->enums()->Get(index)->name()->string_view()
                                        : std::string_view();
        if (target == "spectra.doc.fb.Color")
        {
            const auto start = fbb.StartTable();
            fbb.AddStruct(at, color);
            return finish(start);
        }
        if (target == "spectra.doc.fb.ColorSource")
        {
            const auto member = fb::CreateExplicitColor(fbb, color);
            const auto start  = fbb.StartTable();
            fbb.AddOffset(at, member);
            // The type field is the one before the value's.
            fbb.AddElement<uint8_t>(static_cast<flatbuffers::voffset_t>(at - 2),
                                    static_cast<uint8_t>(fb::ColorSource::ExplicitColor));
            return finish(start);
        }
        return fail("not a colour");
    }

    // An enum: its value's name, or number.
    if (index >= 0 && type <= reflection::ULong)
    {
        const auto* values = schema->enums()->Get(index)->values();
        const auto* text   = std::get_if<std::string_view>(&value);
        const auto* number = std::get_if<int64_t>(&value);
        std::string names;
        for (const auto* v : *values)
        {
            if ((text && v->name()->string_view() == *text) || (number && v->value() == *number))
            {
                const auto start = fbb.StartTable();
                add_integer(fbb, at, type, v->value());
                return finish(start);
            }
            names += (names.empty() ? "" : ", ") + v->name()->str();
        }
        return fail("expected one of " + names);
    }

    if (type == reflection::String)
    {
        const auto* text = std::get_if<std::string_view>(&value);
        if (!text)
            return fail("a string");
        const auto string = fbb.CreateString(*text);
        const auto start  = fbb.StartTable();
        fbb.AddOffset(at, string);
        return finish(start);
    }

    if (type == reflection::Bool)
    {
        const auto* on = std::get_if<bool>(&value);
        if (!on)
            return fail("a bool");
        const auto start = fbb.StartTable();
        add_integer(fbb, at, type, *on ? 1 : 0);
        return finish(start);
    }

    const auto* integer = std::get_if<int64_t>(&value);
    const auto* real    = std::get_if<double>(&value);
    const auto  range   = range_of(*field);
    const auto  within  = [&](double v)
    {
        const auto limits = integer_bounds(type);
        return (!limits || (v >= limits->lo && v <= limits->hi))
               && (!range || (v >= range->lo && v <= range->hi));
    };
    const auto out_of_range = [&]
    {
        return fail(range ? "outside its range, "
                                + field->attributes()->LookupByKey("range")->value()->str()
                          : std::string("outside its type's range"));
    };
    if (integer_bounds(type))
    {
        if (!integer)
            return fail("an integer");
        if (!within(static_cast<double>(*integer)))
            return out_of_range();
        const auto start = fbb.StartTable();
        add_integer(fbb, at, type, *integer);
        return finish(start);
    }
    if (type == reflection::Float || type == reflection::Double)
    {
        if (!integer && !real)
            return fail("a number");
        const double v = real ? *real : static_cast<double>(*integer);
        if (!std::isfinite(v)
            || (type == reflection::Float && std::abs(v) > std::numeric_limits<float>::max()))
            return fail("not a finite number");
        if (!within(v))
            return out_of_range();
        const auto start = fbb.StartTable();
        if (type == reflection::Float)
            fbb.AddElement<float>(at, static_cast<float>(v));
        else
            fbb.AddElement<double>(at, v);
        return finish(start);
    }
    return fail("needs a state buffer (spectra_set_state)");
}

const char* kind_table_name(const Series& series)
{
    return fb::EnumNameSeriesKind(capture_kind(series).type);
}

}   // namespace spectra::doc
