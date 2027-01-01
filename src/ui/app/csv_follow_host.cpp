#include "ui/app/csv_follow_host.hpp"

#include <spectra/figure_registry.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <utility>

#ifdef SPECTRA_USE_IMGUI
    #include "ui/app/stdin_spool.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/data/table_file.hpp"
    #include "ui/data_sidebar/builtin_providers.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/workspace/binding_resolver.hpp"
#endif

namespace spectra
{

#ifdef SPECTRA_USE_IMGUI

namespace
{

// A notification about a file that somebody may have to act on: it can wait for a
// while, but not for ever in a file that goes on growing.
constexpr float NEW_ROWS_SECONDS = 20.0f;

std::string name_of(const std::string& path)
{
    return std::filesystem::path(path).filename().string();
}

// Only the last one about a file is shown.
std::string toast_key(const std::string& path)
{
    return "csv file:" + std::filesystem::path(path).lexically_normal().generic_string();
}

bool is_same(const std::string& a, const std::string& b)
{
    return std::filesystem::path(a).lexically_normal()
           == std::filesystem::path(b).lexically_normal();
}

std::string curves_text(size_t n)
{
    return n == 1 ? "1 curve" : std::to_string(n) + " curves";
}

ui::data_sidebar::CsvProvider* csv_of(WindowUIContext& ui)
{
    return ui.data_sidebar.csv_provider();
}

}   // namespace

CsvFollowHost::CsvFollowHost(FigureRegistry&                                figures,
                             std::function<std::vector<WindowUIContext*>()> windows,
                             std::function<void()>                          wake)
    : figures_(figures), windows_(std::move(windows)),
      follow_({
          .figures =
              [this]
          {
              std::vector<Figure*> out;
              for (const FigureId id : figures_.all_ids())
                  if (Figure* figure = figures_.get(id))
                      out.push_back(figure);
              return out;
          },
          .locate =
              [this](const Figure& figure, const std::string& source)
          {
              const WindowUIContext* ui = window_of(figure);
              return ui && ui->locate_csv_file ? ui->locate_csv_file(source) : std::string();
          },
          .listed = [this](const std::string& path) -> std::optional<CsvFollow::Host::Listed>
          {
              for (WindowUIContext* ui : windows_())
                  if (const auto* file = csv_of(*ui) ? csv_of(*ui)->file_at(path) : nullptr)
                      return CsvFollow::Host::Listed{
                          .options = file->data->options,
                          .stamp   = CsvFileStamp{file->bytes, file->written},
                          .rows    = file->data->num_rows};
              return std::nullopt;
          },
          .undo =
              [this](const Figure& figure)
          {
              WindowUIContext* ui = window_of(figure);
              return ui ? &ui->undo_mgr : nullptr;
          },
          // New rows are not the user's edit; edits made before are.
          .before =
              [this]
          {
              changed_ = true;
              for (WindowUIContext* ui : windows_())
                  ui->document.detect_changes();
          },
          .after =
              [this]
          {
              for (WindowUIContext* ui : windows_())
                  ui->document.absorb_external_changes();
          },
          .wake = std::move(wake),
      })
{
    join_windows();   // files open before the first update()
}

CsvFollowHost::~CsvFollowHost()
{
    for (WindowUIContext* ui : windows_())
        ui->csv_follow = nullptr;
}

void CsvFollowHost::join_windows()
{
    for (WindowUIContext* ui : windows_())
        ui->csv_follow = this;
}

WindowUIContext* CsvFollowHost::window_of(const Figure& figure) const
{
    for (WindowUIContext* ui : windows_())
        for (const FigureId id : ui->fig_mgr->figure_ids())
            if (figures_.get(id) == &figure)
                return ui;
    return nullptr;
}

std::vector<WindowUIContext*> CsvFollowHost::windows_with(const std::string& path)
{
    std::vector<WindowUIContext*> out;
    for (WindowUIContext* ui : windows_())
    {
        std::vector<const Figure*> figures;
        for (const FigureId id : ui->fig_mgr->figure_ids())
            figures.push_back(figures_.get(id));
        if ((csv_of(*ui) && csv_of(*ui)->file_at(path))
            || std::ranges::any_of(follow_.files_in(figures),
                                   [&](const std::string& file) { return is_same(file, path); }))
            out.push_back(ui);
    }
    return out;
}

std::vector<std::string> CsvFollowHost::files_of(const Figure& figure)
{
    std::vector<std::string> files = follow_.files_in({&figure});
    std::erase_if(files, [this](const std::string& path) { return !is_text(path); });
    return files;
}

// Asked while menus are drawn: the file is looked at once.
bool CsvFollowHost::is_text(const std::string& path)
{
    for (WindowUIContext* ui : windows_())
        if (const auto* file = csv_of(*ui) ? csv_of(*ui)->file_at(path) : nullptr)
            return file->data->source == CsvSource::Text;
    const auto [it, is_new] = text_.try_emplace(path, true);
    if (is_new)
    {
        std::string why_not;
        it->second = find_table_reader(path, why_not) == nullptr;
    }
    return it->second;
}

std::vector<std::string> CsvFollowHost::followed_files(const WindowUIContext& ui)
{
    std::vector<const Figure*> figures;
    for (const FigureId id : ui.fig_mgr->figure_ids())
        figures.push_back(figures_.get(id));
    std::vector<std::string> files = follow_.files_in(figures);
    std::erase_if(files,
                  [this](const std::string& path)
                  { return !follows(path) || is_stdin_file(path); });
    return files;
}

void CsvFollowHost::choose(const std::string& path, bool on)
{
    if (on == follow_.follows(path))
        return;
    const bool input = input_ && is_same(path, input_->path()) && !input_->ended();
    if (on)
        follow_.follow(path, input ? input_ : nullptr);
    else
        follow_.unfollow(path);
    if (input)
        input_->set_followed(on);
    const std::string cut =
        on && input_ && is_same(path, input_->path()) ? input_->cut_short() : std::string();
    for (WindowUIContext* ui : windows_with(path))
    {
        ui->toasts.dismiss_replacing(toast_key(path));
        if (!cut.empty())
            ui->toasts.warning("The input is not read any further", cut);
        // It is saved with the window's figures.
        if (!ui->document.path().empty())
            ui->document.mark_modified();
    }
}

void CsvFollowHost::read_again(const std::string& path)
{
    follow_.read_again(path);
    for (WindowUIContext* ui : windows_())
        ui->toasts.dismiss_replacing(toast_key(path));
}

void CsvFollowHost::read_input(std::shared_ptr<StdinSpool>                  input,
                               std::function<void(const std::string& path)> open)
{
    input_      = std::move(input);
    open_input_ = std::move(open);
    follow_.follow(input_->path(), input_);
}

bool CsvFollowHost::update()
{
    join_windows();
    const std::vector<CsvFollowEvent> events = follow_.update();
    for (const CsvFollowEvent& event : events)
        tell(event);
    const bool news = std::exchange(changed_, false) || !events.empty();
    if (!follow_.follows_any())
        return news;
    // Plotted from what the Column Picker read before the last rows came.
    for (WindowUIContext* ui : windows_())
        if (auto* csv = csv_of(*ui))
            for (const auto& file : csv->files())
                if (const auto rows = follow_.rows_of(file.path, file.data->options);
                    rows
                    && rows->rows_before + rows->num_rows
                           > file.data->rows_before + file.data->num_rows)
                {
                    csv->take_rows(file.path, rows, nullptr, {file.bytes, file.written});
                    return true;   // the list has changed: the others next time
                }
    return news;
}

void CsvFollowHost::tell(const CsvFollowEvent& event)
{
    using Kind              = CsvFollowEvent::Kind;
    const std::string name  = name_of(event.path);
    const std::string key   = toast_key(event.path);
    const bool        input = input_ && is_same(event.path, input_->path());
    if (input && event.kind == Kind::Rows && open_input_)
    {
        for (WindowUIContext* ui : windows_())
            ui->toasts.dismiss_replacing(key);
        // Listed, for when the Column Picker is closed again.
        if (WindowUIContext* first = windows_().empty() ? nullptr : windows_().front())
            first->data_sidebar.add_unloaded_files({input_->path()});
        std::exchange(open_input_, nullptr)(input_->path());
    }
    auto windows = event.kind == Kind::Rows ? windows_() : windows_with(event.path);
    if (input && windows.empty())   // nothing is plotted of it yet
        windows = windows_();
    for (WindowUIContext* ui : windows)
    {
        switch (event.kind)
        {
            case Kind::Rows:
                if (auto* csv = csv_of(*ui))
                    csv->take_rows(event.path, event.data, event.rows.get(), event.stamp);
                break;
            case Kind::Grew:
            {
                const auto id = ui->toasts.info_replacing(key, name + " has new rows");
                ui->toasts.set_lifetime(id, NEW_ROWS_SECONDS);
                ui->toasts.set_action(id,
                                      "Follow",
                                      [this, path = event.path] { choose(path, true); });
                break;
            }
            case Kind::Changed:
            {
                const auto id = ui->toasts.info_replacing(key,
                                                          name + " changed",
                                                          "Its curves show what it had before");
                ui->toasts.set_lifetime(id, 0.0f);
                ui->toasts.set_action(id,
                                      "Reload",
                                      [imgui = ui->imgui_ui.get(), path = event.path]
                                      { imgui->reload_csv_file(path); });
                break;
            }
            case Kind::Reloaded:
            {
                std::string detail = event.curves == 0
                                         ? std::string()
                                         : curves_text(event.curves)
                                               + (event.curves == 1 ? " shows" : " show")
                                               + " what is in it now";
                if (event.kept > 0)
                    detail += (detail.empty() ? "" : "\n") + curves_text(event.kept)
                              + " stayed: " + event.text;
                detail += not_updated_text(event.not_updated);
                const auto id = ui->toasts.info_replacing(key, name + " was written again", detail);
                ui->toasts.set_lifetime(id, NEW_ROWS_SECONDS);
                break;
            }
            case Kind::Left:
                ui->toasts.info("Not every curve follows " + (input ? "the input" : name),
                                not_updated_text(event.not_updated).substr(1));
                break;
            case Kind::Trouble:
                if (input && open_input_)
                {
                    const auto id =
                        ui->toasts.info_replacing(key, "Waiting for rows on standard input");
                    ui->toasts.set_lifetime(id, 0.0f);
                }
                else
                    ui->toasts.warning(name + " cannot be read",
                                       event.text + ". Its curves stay, and it is tried again");
                break;
            case Kind::Trimmed:
                ui->toasts.info(
                    std::format("{} is long: its first rows go now", input ? "The input" : name),
                    "Its curves keep the newest " + std::to_string(event.data->num_rows) + " rows");
                break;
            case Kind::Ended:
            {
                const size_t rows = event.data ? event.data->rows_before + event.data->num_rows : 0;
                ui->toasts.dismiss_replacing(key);
                if (const std::string cut = input_ ? input_->cut_short() : ""; !cut.empty())
                    ui->toasts.warning("The input is not read any further", cut);
                else if (rows == 0)
                    ui->toasts.warning("There was no data on standard input", event.text);
                else
                    ui->toasts.info(
                        "The input has ended",
                        rows == 1 ? "It had 1 row" : "It had " + std::to_string(rows) + " rows");
                break;
            }
        }
    }
}

#endif

}   // namespace spectra
