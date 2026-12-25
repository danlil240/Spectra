// automation_dispatch.cpp — Context checks, param validation, handler wrapping.

#include "automation_dispatch.hpp"
#include "core/json_key.hpp"

#include "automation_json.hpp"
#include "automation_server.hpp"

#include <spectra/app.hpp>

#include "ui/app/window_ui_context.hpp"

#include <cmath>
#include <format>
#include <sstream>
#include <string_view>

namespace spectra
{

bool json_has_key(const std::string& json, const std::string& key)
{
    return json_find_key(json, key) != std::string::npos;
}

bool check_automation_context(AutomationContextFlag flags,
                              App*                  app,
                              WindowUIContext*      ui_ctx,
                              std::string&          error)
{
    using F = AutomationContextFlag;

    if (has_automation_flag(flags, F::UiContext) && !ui_ctx)
    {
        error = "No UI context";
        return false;
    }

#ifdef SPECTRA_USE_IMGUI
    if (has_automation_flag(flags, F::ImGui) && !ui_ctx)
    {
        error = "No UI context";
        return false;
    }
#else
    if (has_automation_flag(flags, F::ImGui))
    {
        error = "ImGui not available";
        return false;
    }
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    (void)0;
#else
    if (has_automation_flag(flags, F::Windowing))
    {
        error = "No windowing backend";
        return false;
    }
#endif

    if (has_automation_flag(flags, F::Backend) && (!app || !app->backend()))
    {
        error = "No backend available";
        return false;
    }

    if (has_automation_flag(flags, F::FigureMgr))
    {
#ifdef SPECTRA_USE_IMGUI
        if (!ui_ctx || !ui_ctx->fig_mgr)
        {
            error = "No figure manager";
            return false;
        }
#else
        error = "ImGui not available";
        return false;
#endif
    }

    return true;
}

namespace
{

// True when @p text is a number that @p spec takes.
bool check_number(const ParamSpec& spec, const std::string& text, std::string& error)
{
    double v    = 0.0;
    size_t used = 0;
    try
    {
        v = std::stod(text, &used);
    }
    catch (...)
    {
        used = 0;
    }
    if (used == 0 || used != text.size() || !std::isfinite(v))
    {
        error = std::string(spec.name) + " must be a number";
        return false;
    }
    if (spec.kind == ParamKind::Int && std::floor(v) != v)
    {
        error = std::string(spec.name) + " must be a whole number";
        return false;
    }
    if (v < spec.min || v > spec.max)
    {
        error = std::format("{} must be between {:.0f} and {:.0f}", spec.name, spec.min, spec.max);
        return false;
    }
    return true;
}

// Calls fn(choice) for each of the values of @p spec.
template <typename Fn>
void for_each_choice(const ParamSpec& spec, Fn&& fn)
{
    std::string_view rest = spec.choices ? spec.choices : "";
    while (!rest.empty())
    {
        const size_t bar = std::min(rest.find('|'), rest.size());
        fn(rest.substr(0, bar));
        rest.remove_prefix(std::min(bar + 1, rest.size()));
    }
}

bool check_choice(const ParamSpec& spec, const std::string& text, std::string& error)
{
    bool        found = false;
    std::string all;
    for_each_choice(spec,
                    [&](std::string_view choice)
                    {
                        found = found || choice == text;
                        all += (all.empty() ? "" : ", ") + std::string(choice);
                    });
    if (!found)
        error = std::string(spec.name) + " must be one of: " + all;
    return found;
}

}   // namespace

bool validate_automation_params(const std::string&            params_json,
                                const std::vector<ParamSpec>& params,
                                std::string&                  error)
{
    for (const auto& spec : params)
    {
        if (!spec.name)
            continue;

        // null is the same as no value.
        const size_t pos = json_value_pos(params_json, spec.name);
        if (pos == std::string::npos || params_json.compare(pos, 4, "null") == 0)
        {
            if (!spec.required)
                continue;
            error = std::string("Missing parameter: ") + spec.name;
            return false;
        }

        const char first = params_json[pos];
        if (spec.kind == ParamKind::NumberList)
        {
            if (first == '[')
                continue;
            error = std::string(spec.name) + " must be a list of numbers";
            return false;
        }

        const std::string text = json_get_string(params_json, spec.name);
        if (spec.kind == ParamKind::String)
        {
            if (first == '[' || first == '{')
            {
                error = std::string(spec.name) + " must be text";
                return false;
            }
            if (spec.required && text.empty())
            {
                error = std::string("Missing or empty parameter: ") + spec.name;
                return false;
            }
            if (spec.choices && !text.empty() && !check_choice(spec, text, error))
                return false;
        }
        else if (!check_number(spec, text, error))
        {
            return false;
        }
    }
    return true;
}

AutomationHandlerFn wrap_automation_handler(AutomationHandlerEntry entry)
{
    return [entry = std::move(entry)](AutomationRequest& req, App* app, WindowUIContext* ui_ctx)
    {
        std::string err;
        if (!check_automation_context(entry.context, app, ui_ctx, err))
        {
            req.response_json = json_error(req.id, err);
            return;
        }
        if (!validate_automation_params(req.params_json, entry.params, err))
        {
            req.response_json = json_error(req.id, err);
            return;
        }
        entry.handler(req, app, ui_ctx);
    };
}

namespace
{

const char* param_kind_name(ParamKind kind)
{
    switch (kind)
    {
        case ParamKind::String:
            return "string";
        case ParamKind::Int:
            return "integer";
        case ParamKind::Number:
            return "number";
        case ParamKind::NumberList:
            return "array";
    }
    return "unknown";
}

const char* context_flag_name(AutomationContextFlag flag)
{
    switch (flag)
    {
        case AutomationContextFlag::UiContext:
            return "ui_context";
        case AutomationContextFlag::ImGui:
            return "imgui";
        case AutomationContextFlag::Windowing:
            return "windowing";
        case AutomationContextFlag::Backend:
            return "backend";
        case AutomationContextFlag::FigureMgr:
            return "figure_mgr";
        default:
            return nullptr;
    }
}

}   // namespace

std::string serialize_handler_catalog(const std::vector<AutomationHandlerEntry>& catalog)
{
    std::ostringstream oss;
    oss << "[";
    for (size_t i = 0; i < catalog.size(); ++i)
    {
        if (i > 0)
            oss << ",";
        const auto& e = catalog[i];
        oss << R"({"method":")" << json_escape(e.method) << R"(","description":")"
            << json_escape(e.description) << R"(","context":[)";
        bool first_ctx = true;
        for (uint8_t bit = 1; bit <= static_cast<uint8_t>(AutomationContextFlag::FigureMgr);
             bit <<= 1)
        {
            const auto flag = static_cast<AutomationContextFlag>(bit);
            if (!has_automation_flag(e.context, flag))
                continue;
            if (const char* name = context_flag_name(flag))
            {
                if (!first_ctx)
                    oss << ",";
                first_ctx = false;
                oss << "\"" << name << "\"";
            }
        }
        oss << "],\"params\":[";
        for (size_t pi = 0; pi < e.params.size(); ++pi)
        {
            if (pi > 0)
                oss << ",";
            const auto& p = e.params[pi];
            oss << R"({"name":")" << json_escape(p.name ? p.name : "") << R"(","type":")"
                << param_kind_name(p.kind) << R"(","required":)" << (p.required ? "true" : "false");
            if (std::isfinite(p.min))
                oss << std::format(R"(,"minimum":{:.0f})", p.min);
            if (std::isfinite(p.max))
                oss << std::format(R"(,"maximum":{:.0f})", p.max);
            if (p.choices)
            {
                oss << R"(,"enum":[)";
                bool first_choice = true;
                for_each_choice(p,
                                [&](std::string_view choice)
                                {
                                    oss << (first_choice ? "\"" : ",\"") << choice << '"';
                                    first_choice = false;
                                });
                oss << "]";
            }
            oss << "}";
        }
        oss << "]}";
    }
    oss << "]";
    return oss.str();
}

}   // namespace spectra
