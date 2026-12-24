// command_availability.hpp — When a command cannot do anything, and why.
// The menus grey such items out; the palette and the shortcuts ask here, so
// that they name the reason instead of doing nothing.

#pragma once

namespace spectra
{

class CommandRegistry;
struct CommandContext;

// Gives the commands that need a figure, a selection, a split canvas, ... their
// Command::unavailable check, and shows the reason as a toast when one of them
// is run all the same.  Call after the commands are registered.
void bind_command_availability(CommandRegistry& registry, const CommandContext& ctx);

}   // namespace spectra
