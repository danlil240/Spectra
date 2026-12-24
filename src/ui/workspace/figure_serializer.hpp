#pragma once

#include <spectra/figure.hpp>
#include <iosfwd>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>

#include "overlay_snapshot.hpp"

namespace spectra
{

struct FigureCopy;

// Binary figure serializer (.spectra format)
// Saves and loads complete figure state: all axes, series data, colors, styles,
// grid settings, limits, labels, legend, camera (3D), etc.
//
// Format: Magic(4) + Version(4) + Chunks...
//   Each chunk: Tag(2) + Length(4) + Data(Length)
//
// Version 8 writes the figure as its document state (src/doc): one chunk
// with every property, one chunk per buffer of series samples, then the
// overlay chunks.  Files of every older version still load.

class FigureSerializer
{
   public:
    // Save a figure to a binary .spectra file. Returns true on success.
    // If overlay is non-null, overlay data (annotations, markers, etc.) is
    // saved as additional chunks.
    static bool save(const std::string&     path,
                     const Figure&          figure,
                     const OverlaySnapshot* overlay = nullptr);

    // Load a figure from a binary .spectra file into an existing Figure.
    // Clears existing axes/series and replaces with file contents.
    // If overlay is non-null, overlay chunks are loaded into it.
    // Returns true on success.
    static bool load(const std::string& path, Figure& figure, OverlaySnapshot* overlay = nullptr);

    // Stream forms of save()/load() (same bytes as the file).  The workspace
    // document format (workspace_document.hpp) embeds one such blob per figure.
    static bool save(std::ostream&          out,
                     const Figure&          figure,
                     const OverlaySnapshot* overlay = nullptr);
    static bool save(std::ostream& out, const FigureCopy& figure);
    static bool load(std::istream& in, Figure& figure, OverlaySnapshot* overlay = nullptr);
    // Gives @p figure, a new one, what the copy holds, without its overlay.  Any
    // thread; the new figure shares nothing with the copy.
    static bool load(const FigureCopy& copy, Figure& figure);

    // The bytes of the figure file at @p path once they load into a new
    // figure, nothing otherwise.  Load an existing figure from them, so a
    // file that does not load leaves that figure as it was.
    static std::optional<std::string> read_checked(const std::string& path);

    // True if @p head (the first bytes of a file) starts with the figure magic.
    static bool has_figure_magic(std::string_view head);

    // Open a native OS save dialog and save the figure.
    // Returns true if the user selected a file and save succeeded.
    static bool save_with_dialog(const Figure& figure, const OverlaySnapshot* overlay = nullptr);

    // Open a native OS open dialog and load into the figure.
    // Returns true if the user selected a file and load succeeded.
    static bool load_with_dialog(Figure& figure, OverlaySnapshot* overlay = nullptr);
};

}   // namespace spectra
