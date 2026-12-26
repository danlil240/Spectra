#pragma once

// stdin_spool.hpp — standard input as a file: `tail -f log.csv | spectra -`.
//
// A thread copies the input to a file of its own in the temporary folder, which is
// opened and followed like any other CSV file and removed with this object.  Old rows
// are cut out of it once they were read and it is long (CsvStream::make_room()).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "ui/data/csv_watch.hpp"

namespace spectra
{

class StdinSpool final : public CsvStream
{
   public:
    // Reads up to `size` bytes into `buffer`: how many, 0 at the end.
    using Read = std::function<std::size_t(char* buffer, std::size_t size)>;

    // The file is cut down to about half of this, and may be twice as long before.
    static constexpr std::uintmax_t MAX_BYTES = 256u * 1024u * 1024u;

    // Null, with the reason in `error`, when nothing is piped in or the file cannot
    // be made.
    static std::shared_ptr<StdinSpool> start(std::string& error);
    // False when standard input is the keyboard.
    static bool                        is_piped();
    static std::shared_ptr<StdinSpool> start(Read           read,
                                             std::string&   error,
                                             std::uintmax_t max_bytes = MAX_BYTES);
    ~StdinSpool() override;
    StdinSpool(const StdinSpool&)            = delete;
    StdinSpool& operator=(const StdinSpool&) = delete;

    const std::string& path() const { return path_; }
    bool               ended() const override;
    std::uintmax_t     make_room(std::uintmax_t data_start, std::uintmax_t read) override;
    // Whether somebody makes room.  While nobody does the input is still taken, so
    // that the program that writes it does not stand still, but what is too much is
    // lost: the input ends there.
    void set_followed(bool followed);
    // Why the input was not taken to its end; empty when it was, or still is.
    std::string cut_short() const;

   private:
    struct State;
    StdinSpool() = default;

    std::string            path_;
    std::shared_ptr<State> state_;
};

// True for the file of a StdinSpool, of this program or another one.
bool is_stdin_file(const std::string& path);

}   // namespace spectra
