#pragma once

// table_readers.hpp — the readers of the files with a table that are not text.
// parse_csv() picks one by the content of the file (table_file.cpp): a new
// format is one more function here, and a line there.

#include <atomic>
#include <cstddef>
#include <string>

#include "ui/data/csv_loader.hpp"

namespace spectra
{

// What to read, and who waits for it.
struct TableRead
{
    static constexpr size_t ALL = static_cast<size_t>(-1);

    CsvOptions               options{};
    size_t                   max_rows = ALL;   // the first rows are enough
    std::atomic<float>*      progress = nullptr;
    const std::atomic<bool>* cancel   = nullptr;

    bool stopped() const { return cancel && cancel->load(std::memory_order_relaxed); }
    // `part` of the work is done, 0 to 1.  False when it shall stop.
    bool go_on(double part) const
    {
        if (progress)
            progress->store(static_cast<float>(part), std::memory_order_relaxed);
        return !stopped();
    }
};

CsvData table_error(std::string error);

CsvData read_npy(const std::string& path, const TableRead& how);
CsvData read_npz(const std::string& path, const TableRead& how);
// MATLAB, version 5 to 7.
CsvData read_mat(const std::string& path, const TableRead& how);
CsvData read_xlsx(const std::string& path, const TableRead& how);

}   // namespace spectra
