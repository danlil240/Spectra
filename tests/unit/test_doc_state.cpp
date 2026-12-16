// Round trips of every document-state property.  The tests themselves are
// generated from src/doc/schema/doc_state.fbs (doc_state_tests.inc); this file
// gives them a C++ object to map to and from.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>

#include "doc/doc_state.hpp"

using namespace spectra;
using namespace spectra::doc;

namespace
{

// A new C++ object of the node type of state S, kept alive by its owner.
template <class S>
struct Fresh;

template <>
struct Fresh<fb::AxesStateT>
{
    Figure figure;
    Axes&  object = figure.subplot(1, 1, 1);
};

template <class S>
void expect_same(const S& got, const S& want, const char* path)
{
    const auto d = diff(want, got);
    EXPECT_TRUE(d.empty()) << path << " changed: " << prop_names<S>(d);
}

template <class S>
S through_file(const S& s)
{
    const std::vector<uint8_t> bytes = encode(s);
    std::optional<S>           back  = decode<S>(bytes);
    EXPECT_TRUE(back.has_value()) << "encoded state does not verify";
    return back ? std::move(*back) : S{};
}

template <class S>
S through_object(const S& s)
{
    Fresh<S> fresh;
    apply(s, fresh.object);
    return capture(fresh.object);
}

template <class S>
void check_defaults()
{
    Fresh<S> fresh;
    expect_same(capture(fresh.object), S{}, "a new object");
}

template <class S>
void check_state(const S& s)
{
    expect_same(through_file(s), s, "the file encoding");
    expect_same(through_object(s), s, "the mapping to the C++ object");
}

// Every property set, then every property back to its default: the paths that
// clear or reset a value run with something to clear.
template <class S>
void check_reset(const S& s)
{
    Fresh<S> fresh;
    apply(s, fresh.object);
    apply(S{}, fresh.object);
    expect_same(capture(fresh.object), S{}, "a reset to the defaults");
}

template <class S, class P>
void check_property(const S& s, P prop)
{
    // The sample must differ from the default in this property alone, or the
    // round trips below would prove nothing about it.
    ASSERT_EQ(diff(S{}, s), std::vector<P>{prop});
    check_state(s);
}

}   // namespace

TEST(DocState, DecodeRejectsGarbage)
{
    const std::vector<uint8_t> bytes = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(decode<fb::AxesStateT>(bytes).has_value());
    EXPECT_FALSE(decode<fb::AxesStateT>({}).has_value());
}

#include "doc/generated/doc_state_tests.inc"
