#pragma once

// workspace_document.hpp — the file File > Save writes: a whole window
// (every figure tab with its data, overlays and the window state) in one
// .spectra file.
//
// Format (little endian):
//   Magic "SPWS"(4) + Version u32
//   JSON length u32 + Workspace::serialize_json() of the window state
//   Figure count u32, then per figure: length u32 + FigureSerializer blob
//
// Other .spectra files are a single figure (FigureSerializer, "SPCF") or a
// JSON workspace/layout; sniff_spectra_file() tells them apart.

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

struct FigureCopy;

struct WorkspaceDocumentContents
{
    std::string              workspace_json;   // Workspace::serialize_json()
    std::vector<std::string> figure_blobs;     // FigureSerializer::save() bytes, tab order
};

enum class SpectraFileKind
{
    Missing,             // cannot be read
    WorkspaceDocument,   // "SPWS": encode_workspace_document()
    Figure,              // "SPCF": FigureSerializer
    Json,                // JSON workspace or layout (Workspace::save, File > Save Layout)
    Unknown,
};

class WorkspaceDocument
{
   public:
    static constexpr uint32_t VERSION = 1;

    // The format stores 32-bit lengths: false when a part is 4 GiB or more.
    static bool        fits(uint64_t part_bytes) { return part_bytes <= UINT32_MAX; }
    static std::string encode(const WorkspaceDocumentContents& contents);
    // The same bytes as encode(), straight to @p out.  False, with the reason in
    // @p error, when a figure cannot be saved.
    static bool write(std::ostream&                  out,
                      const std::string&             workspace_json,
                      const std::vector<FigureCopy>& figures,
                      std::string*                   error = nullptr);
    // False for anything that is not a complete, supported document.
    static bool decode(std::string_view bytes, WorkspaceDocumentContents& out);

    // Atomic write (temp file + rename), used for the small per-user files too:
    // a write that fails leaves the old file as it was.  On failure @p error
    // says why.  @p durable waits until the bytes are on the disk before the
    // rename, so not even a power loss leaves an empty file.
    static bool write_file(const std::string& path,
                           std::string_view   bytes,
                           std::string*       error   = nullptr,
                           bool               durable = false);
    // @p write writes the bytes; false, with the reason in its second argument
    // if it knows one, fails the write.
    using Writer = std::function<bool(std::ostream& out, std::string& error)>;
    static bool write_file(const std::string& path,
                           const Writer&      write,
                           std::string*       error   = nullptr,
                           bool               durable = false);
    static bool read_file(const std::string& path, std::string& bytes);

    static bool            has_magic(std::string_view head);
    static SpectraFileKind sniff(std::string_view head);
    static SpectraFileKind sniff_file(const std::string& path);
};

}   // namespace spectra
