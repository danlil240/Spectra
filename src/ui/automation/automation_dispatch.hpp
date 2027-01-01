// automation_dispatch.hpp — Pre-flight validation and handler wrapping for automation.

#pragma once

#include "automation_handler.hpp"

#include <string>
#include <vector>

namespace spectra
{

class App;
class JsonValue;
struct WindowUIContext;

bool check_automation_context(AutomationContextFlag flags,
                              App*                  app,
                              WindowUIContext*      ui_ctx,
                              std::string&          error);

bool validate_automation_params(const JsonValue&              given,
                                const std::vector<ParamSpec>& params,
                                std::string&                  error);

AutomationHandlerFn wrap_automation_handler(AutomationHandlerEntry entry);

std::string serialize_handler_catalog(const std::vector<AutomationHandlerEntry>& catalog);

}   // namespace spectra
