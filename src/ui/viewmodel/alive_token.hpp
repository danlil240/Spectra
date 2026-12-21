#pragma once

#include <memory>

namespace spectra
{

// Tells an undo step whether the view model it reaches is still there.  A
// view model's own state (overrides, selection, its tab title) is not in the
// figure's document, so its undo steps keep callbacks; they hold watch() and
// do nothing once it has expired.  A copy (or move) is a new object with a
// life of its own, so it gets its own token: it never keeps another alive.
class AliveToken
{
   public:
    AliveToken() = default;
    AliveToken(const AliveToken&) {}
    AliveToken& operator=(const AliveToken&) { return *this; }

    std::weak_ptr<const void> watch() const { return alive_; }

   private:
    std::shared_ptr<const void> alive_ = std::make_shared<char>();
};

}   // namespace spectra
