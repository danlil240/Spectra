#pragma once

// log_plots.hpp — the curves of whole logs: another log in place of one ("Replace File..."),
// and the same fields of several logs in the same plots.  Like replace_csv() and the
// Column Picker for CSV files.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ui/workspace/binding_resolver.hpp"

namespace spectra
{
class UndoManager;
}

namespace spectra::ui::logs
{

class LogBrowserPanel;

// Fills @p series, on @p axes, with the field of an open log that @p binding names.
BindingResult read_log_field(const LogBrowserPanel& logs,
                             const DataBinding&     binding,
                             Axes&                  axes,
                             Series&                series);

struct LogReplacement
{
    CsvReload curves;
    bool      closed   = false;   // the old log, which has no curve any more
    bool      computed = false;   // curves that an add-on made of the old log stay as they are
};

// Gives the curves of @p figures that are of the log @p from the fields of the same names of
// the log @p to, which is open in @p logs: replace_log_curves().  The old log is closed when no
// curve of it is left.  One undo step, which brings that back too.  @p from and @p to are
// log_source() paths; @p from "": the curves that name no log.
// @p was_open: @p to was open before, for plots of its own.
// @p ulog reads the ULog fields; null: @p logs does.
// @p also runs within the undo step once curves show the new log.
LogReplacement replace_log(UndoManager*                 undo,
                           LogBrowserPanel&             logs,
                           UlogBindingProvider*         ulog,
                           const std::string&           from,
                           const std::string&           to,
                           bool                         was_open,
                           const std::function<void()>& also = {});

// A curve of another log and the field of the same name of this one.
struct SameField
{
    Axes*       axes = nullptr;
    Series*     of   = nullptr;
    std::string binding{};   // to the field of this one
};

// What add_log_to_plots() tries to add to @p figure: for each curve of another log the field
// of the log @p file_id, where that is not drawn yet.
std::vector<SameField> fields_to_add(const LogBrowserPanel&     logs,
                                     const UlogBindingProvider* ulog,
                                     const Figure&              figure,
                                     uint32_t                   file_id);
// Draws them, named by their logs and in one colour per log.  When a plot shows several
// curves of a log, in the colours of those and in one line style per log.  One undo step.  Returns
// how many.
size_t add_log_to_plots(LogBrowserPanel&     logs,
                        UlogBindingProvider* ulog,
                        Figure&              figure,
                        uint32_t             file_id);

// The field @p field of the log @p file_id and of each other open log that has it.
struct LogFieldOf
{
    uint32_t file_id = 0;
    size_t   field   = 0;
};
std::vector<LogFieldOf> field_of_all(const LogBrowserPanel& logs, uint32_t file_id, size_t field);

}   // namespace spectra::ui::logs
