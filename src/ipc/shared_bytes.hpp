#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace spectra::ipc
{

// The bytes of one samples buffer, shared by the documents copied from one
// another: a copy costs nothing, and edit() copies only a buffer another
// document still has.  A document and its copies stay on one thread.
class SharedBytes
{
   public:
    using value_type     = uint8_t;
    using const_iterator = const uint8_t*;

    SharedBytes() = default;
    SharedBytes(std::vector<uint8_t> v)   // NOLINT(google-explicit-constructor)
        : bytes_(std::make_shared<std::vector<uint8_t>>(std::move(v)))
    {
    }

    const std::vector<uint8_t>& bytes() const
    {
        static const std::vector<uint8_t> none;
        return bytes_ ? *bytes_ : none;
    }

    // The bytes to write, this object's own from here on.
    std::vector<uint8_t>& edit()
    {
        if (!bytes_)
            bytes_ = std::make_shared<std::vector<uint8_t>>();
        else if (bytes_.use_count() > 1)
            bytes_ = std::make_shared<std::vector<uint8_t>>(*bytes_);
        return *bytes_;
    }

    // The bytes themselves, moved out when nothing else has them; empty after.
    std::vector<uint8_t> take()
    {
        std::vector<uint8_t> out;
        if (bytes_ && bytes_.use_count() == 1)
            out = std::move(*bytes_);
        else if (bytes_)
            out = *bytes_;
        bytes_.reset();
        return out;
    }

    bool shares(const SharedBytes& o) const { return bytes_ && bytes_ == o.bytes_; }

    const uint8_t* data() const { return bytes().data(); }
    size_t         size() const { return bytes().size(); }
    bool           empty() const { return bytes().empty(); }
    const uint8_t* begin() const { return data(); }
    const uint8_t* end() const { return data() + size(); }

    friend bool operator==(const SharedBytes& a, const SharedBytes& b)
    {
        return a.bytes_ == b.bytes_ || a.bytes() == b.bytes();
    }
    friend bool operator==(const SharedBytes& a, const std::vector<uint8_t>& b)
    {
        return a.bytes() == b;
    }

   private:
    std::shared_ptr<std::vector<uint8_t>> bytes_;
};

}   // namespace spectra::ipc
