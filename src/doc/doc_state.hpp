#pragma once

// Document state: one value type per node (flatc's object API, from
// src/doc/schema/doc_state.fbs), its property table, and the one hand mapping
// between those values and the C++ classes that hold them today.

#include <cstdint>
#include <flatbuffers/flatbuffers.h>
#include <optional>
#include <span>
#include <vector>

#include "doc/generated/doc_state_props.hpp"

namespace spectra
{
class Axes;
}

namespace spectra::doc
{

// The FlatBuffers bytes of @p state: what files store and messages carry.
template <class State>
std::vector<uint8_t> encode(const State& state)
{
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(State::TableType::Pack(fbb, &state));
    const uint8_t* p = fbb.GetBufferPointer();
    return {p, p + fbb.GetSize()};
}

// The state in @p bytes, or nothing when they are not a valid buffer of it.
template <class State>
std::optional<State> decode(std::span<const uint8_t> bytes)
{
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!verifier.VerifyBuffer<typename State::TableType>(nullptr))
        return std::nullopt;
    State out;
    flatbuffers::GetRoot<typename State::TableType>(bytes.data())->UnPackTo(&out);
    return out;
}

// ─── Hand mapping ────────────────────────────────────────────────────────────
// capture() reads every schema property of an object; apply() sets them all.
// The generated tests (doc_state_tests.inc) fail when either misses one.

fb::AxesStateT capture(const Axes& axes);
void           apply(const fb::AxesStateT& state, Axes& axes);

}   // namespace spectra::doc
