// One pass over a finished document buffer: zeroes the vtable entry of every
// union type field that has no value.  ForceDefaults(true) writes such a type
// (NONE without its value), which strict verifiers (Rust's) refuse.

#include <cstdint>
#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection_generated.h>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "doc_state_bfbs/doc_state_bfbs_generated.h"

namespace spectra::doc
{

namespace
{

// Reads sizeof(T) bytes at @p pos as T; false when the read leaves the buffer.
template <class T>
bool read_at(const uint8_t* buf, size_t size, size_t pos, T* out)
{
    if (pos > size || size - pos < sizeof(T))
        return false;
    *out = flatbuffers::ReadScalar<T>(buf + pos);
    return true;
}

// The field with @p id, or null (fields() is sorted by name, not id).
const reflection::Field* field_with_id(const reflection::Object* object, int id)
{
    const auto* fields = object->fields();
    for (flatbuffers::uoffset_t i = 0; i < fields->size(); ++i)
        if (fields->Get(i)->id() == id)
            return fields->Get(i);
    return nullptr;
}

// Walks the buffer from the root, collecting what the fix-up needs: the
// vtable entries of the empty union types, and which objects share each
// vtable.
class EmptyUnionScan
{
   public:
    EmptyUnionScan(const uint8_t* buf, size_t size, const reflection::Schema* schema)
        : buf_(buf), size_(size), schema_(schema)
    {
    }

    void visit(size_t pos, const reflection::Object* object)
    {
        if (!visited_.insert(pos).second)
            return;
        flatbuffers::soffset_t delta = 0;
        if (!read_at(buf_, size_, pos, &delta))
            return;
        const size_t           vt          = pos - size_t(delta);
        flatbuffers::voffset_t vtable_size = 0;
        if (!read_at(buf_, size_, vt, &vtable_size))
            return;
        users_[vt].insert(object);
        // The vtable entry for voffset @p fo: the field's offset from @p pos,
        // or 0 when the field is absent or the vtable does not cover it.
        const auto entry_at = [&](flatbuffers::voffset_t fo)
        {
            flatbuffers::voffset_t entry = 0;
            return fo < vtable_size && read_at(buf_, size_, vt + fo, &entry) ? entry : 0;
        };
        const auto* fields = object->fields();
        for (flatbuffers::uoffset_t i = 0; i < fields->size(); ++i)
        {
            const reflection::Field*     field = fields->Get(i);
            const reflection::Type*      type  = field->type();
            const flatbuffers::voffset_t entry = entry_at(field->offset());
            switch (type->base_type())
            {
                case reflection::UType:
                {
                    // The union's value field is the one with id()+1: a type field
                    // without its value is what the fix-up removes.
                    const reflection::Field* value = field_with_id(object, field->id() + 1);
                    if (entry != 0 && (value == nullptr || entry_at(value->offset()) == 0))
                    {
                        candidates_.push_back({vt, field->offset()});
                        uint8_t kind = 0;
                        lacks_value_ =
                            lacks_value_ || !read_at(buf_, size_, pos + entry, &kind) || kind != 0;
                    }
                    break;
                }
                case reflection::Obj:
                    if (entry != 0)
                        visit_offset(pos + entry, table_at(type->index()));
                    break;
                case reflection::Vector:
                {
                    if (type->element() != reflection::Obj || entry == 0)
                        break;
                    const reflection::Object* child = table_at(type->index());
                    // The field holds an offset to the vector, relative to itself.
                    flatbuffers::uoffset_t to_vec = 0;
                    if (child == nullptr || !read_at(buf_, size_, pos + entry, &to_vec))
                        break;
                    const size_t           vec   = pos + entry + to_vec;
                    flatbuffers::uoffset_t count = 0;
                    if (read_at(buf_, size_, vec, &count))
                        for (flatbuffers::uoffset_t n = 0; n < count; ++n)
                        {
                            // Each element is a uoffset relative to its own position.
                            const size_t element = vec + sizeof(flatbuffers::uoffset_t) * (n + 1);
                            flatbuffers::uoffset_t target = 0;
                            if (!read_at(buf_, size_, element, &target))
                                break;   // positions only grow: the rest are out of range too
                            visit(element + target, child);
                        }
                    break;
                }
                case reflection::Union:
                {
                    if (entry == 0)
                        break;
                    // The type byte sits in the UType partner (id()-1); absent means NONE.
                    uint8_t                  kind       = 0;
                    const reflection::Field* type_field = field_with_id(object, field->id() - 1);
                    if (type_field != nullptr)
                    {
                        const flatbuffers::voffset_t type_entry = entry_at(type_field->offset());
                        if (type_entry != 0)
                            read_at(buf_, size_, pos + type_entry, &kind);   // unreadable: NONE
                    }
                    if (kind == 0)
                        break;
                    const auto* enums = schema_->enums();
                    if (type->index() < 0 || size_t(type->index()) >= enums->size())
                        break;
                    const reflection::EnumVal* value =
                        enums->Get(type->index())->values()->LookupByKey(int64_t(kind));
                    const reflection::Object* child =
                        value == nullptr || value->union_type() == nullptr
                            ? nullptr
                            : table_at(value->union_type()->index());
                    visit_offset(pos + entry, child);
                    break;
                }
                default:
                    break;
            }
        }
    }

    const auto& users() const { return users_; }
    const auto& candidates() const { return candidates_; }
    // Whether a union names a type (not NONE) and has no value.
    bool lacks_value() const { return lacks_value_; }

   private:
    void visit_offset(size_t data, const reflection::Object* child)
    {
        flatbuffers::uoffset_t target = 0;
        if (child != nullptr && read_at(buf_, size_, data, &target))
            visit(data + target, child);
    }

    // The object at @p index, or null when out of range or a struct (struct
    // fields are inline: no table to visit).
    const reflection::Object* table_at(int index) const
    {
        const auto* objects = schema_->objects();
        if (index < 0 || size_t(index) >= objects->size())
            return nullptr;
        const reflection::Object* object = objects->Get(index);
        return object->is_struct() ? nullptr : object;
    }

    const uint8_t*                                                            buf_;
    size_t                                                                    size_;
    const reflection::Schema*                                                 schema_;
    std::unordered_set<size_t>                                                visited_;
    std::unordered_map<size_t, std::unordered_set<const reflection::Object*>> users_;
    std::vector<std::pair<size_t, size_t>> candidates_;   // (vtable, voffset) to zero
    bool                                   lacks_value_ = false;
};

// The schema of doc_state.fbs, embedded by the build; parsed once.
const reflection::Schema* doc_schema()
{
    static const reflection::Schema* schema =
        reflection::GetSchema(fb::FigureDocBinarySchema::data());
    return schema;
}

}   // namespace

bool unions_have_values(std::span<const uint8_t> buf, std::string_view root_table)
{
    const std::string         name(root_table);
    const reflection::Object* root = doc_schema()->objects()->LookupByKey(name.c_str());
    flatbuffers::uoffset_t    pos  = 0;
    if (root == nullptr || !read_at(buf.data(), buf.size(), 0, &pos))
        return false;
    EmptyUnionScan scan(buf.data(), buf.size(), doc_schema());
    scan.visit(pos, root);
    return !scan.lacks_value();
}

bool drop_empty_union_types(std::span<uint8_t> buf, std::string_view root_table)
{
    const reflection::Schema* schema = doc_schema();
    const std::string         name(root_table);   // the key is compared with strcmp
    const reflection::Object* root = schema->objects()->LookupByKey(name.c_str());
    if (root == nullptr)
        throw std::invalid_argument("drop_empty_union_types: unknown root table " + name);

    EmptyUnionScan         scan(buf.data(), buf.size(), schema);
    flatbuffers::uoffset_t root_pos = 0;
    if (read_at(buf.data(), buf.size(), 0, &root_pos))
        scan.visit(root_pos, root);

    // A vtable shared by tables of another type: zeroing its entry would change
    // what the other type reads there; let the caller rebuild without DedupVtables.
    for (const auto& [vt, fo] : scan.candidates())
    {
        const auto users = scan.users().find(vt);
        if (users != scan.users().end() && users->second.size() > 1)
            return false;
    }
    for (const auto& [vt, fo] : scan.candidates())
        flatbuffers::WriteScalar(buf.data() + vt + fo, flatbuffers::voffset_t(0));
    return true;
}

}   // namespace spectra::doc