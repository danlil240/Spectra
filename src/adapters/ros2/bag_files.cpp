#include "bag_files.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <exception>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

#include <rosbag2_storage/bag_metadata.hpp>
#include <rosbag2_storage/metadata_io.hpp>
#include <rosbag2_storage/serialized_bag_message.hpp>

#include "bag_disk_size.hpp"

#ifdef SPECTRA_ROSBAG2_COMPRESSION
    #include <rosbag2_compression/base_decompressor_interface.hpp>
    #include <rosbag2_compression/compression_factory.hpp>
#endif

namespace spectra::adapters::ros2
{

namespace fs = std::filesystem;

namespace
{

bool is_mcap_cut_off(std::ifstream& file)
{
    // An MCAP file ends as it begins.
    std::array<char, 8> head{};
    std::array<char, 8> tail{};
    file.read(head.data(), head.size());
    file.seekg(-static_cast<std::streamoff>(tail.size()), std::ios::end);
    file.read(tail.data(), tail.size());
    return !file || head != tail;
}

bool is_sqlite_cut_off(std::ifstream& file)
{
    std::array<unsigned char, 100> header{};
    file.read(reinterpret_cast<char*>(header.data()), header.size());
    if (!file)
        return true;
    const auto number = [&](size_t at, size_t bytes)
    {
        uint64_t value = 0;
        for (size_t i = at; i < at + bytes; ++i)
            value = value << 8 | header[i];
        return value;
    };
    // The size in pages, which counts when the same version wrote it and the file.
    const uint64_t pages     = number(28, 4);
    const uint64_t page_size = number(16, 2) == 1 ? 65536 : number(16, 2);
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    return number(24, 4) == number(92, 4) && size >= 0
           && static_cast<uint64_t>(size) < pages * page_size;
}

// Its format when the bag is compressed that way ("FILE" or "MESSAGE"), else empty.
std::string format_of(const rosbag2_storage::BagMetadata& metadata, std::string_view mode)
{
    const bool same =
        std::ranges::equal(metadata.compression_mode,
                           mode,
                           [](unsigned char a, unsigned char b) { return std::toupper(a) == b; });
    return same ? metadata.compression_format : std::string();
}

bool is_plain_storage_file(const fs::path& file)
{
    return is_bag_storage_file(file) && !is_compressed_bag_file(file);
}

fs::path new_temp_folder()
{
    std::random_device random;
    for (;;)
    {
        const fs::path folder =
            fs::temp_directory_path() / ("spectra-bag-" + std::to_string(random()));
        if (fs::create_directory(folder))
            return folder;
    }
}

}   // namespace

std::mutex& rosbag2_plugin_mutex()
{
    static std::mutex m;
    return m;
}

bool is_cut_off(const fs::path& storage_file)
{
    if (!is_plain_storage_file(storage_file))
        return false;
    std::ifstream file(storage_file, std::ios::binary);
    if (!file)
        return false;   // whoever opens it says why
    return has_extension(storage_file, ".mcap") ? is_mcap_cut_off(file) : is_sqlite_cut_off(file);
}

std::string cut_off_text(const std::string& bag_path)
{
    std::error_code       ec;
    std::vector<fs::path> files;
    if (fs::is_directory(bag_path, ec))
    {
        for (fs::directory_iterator it(bag_path, ec), end; !ec && it != end; it.increment(ec))
            files.push_back(it->path());
        std::ranges::sort(files);
    }
    else
    {
        files.emplace_back(bag_path);
    }
    const auto cut_off = std::ranges::find_if(files, is_cut_off);
    if (cut_off == files.end())
        return {};
    return cut_off->filename().string()
           + " has no end: it is damaged, or still being recorded. A part of its messages is "
             "missing.";
}

std::string message_compression(const rosbag2_storage::BagMetadata& metadata,
                                const std::string&                  bag_path)
{
    if (!metadata.compression_mode.empty())
        return format_of(metadata, "MESSAGE");
    // One file of a bag may not know it: its folder does.
    const std::string           folder = fs::path(bag_path).parent_path().string();
    rosbag2_storage::MetadataIo io;
    if (folder.empty() || !io.metadata_file_exists(folder))
        return {};
    return format_of(io.read_metadata(folder), "MESSAGE");
}

// ---------------------------------------------------------------------------
// BagUnpacker
// ---------------------------------------------------------------------------

#ifdef SPECTRA_ROSBAG2_COMPRESSION

struct BagUnpacker::Impl
{
    rosbag2_compression::CompressionFactory                         factory;   // outlives it
    std::shared_ptr<rosbag2_compression::BaseDecompressorInterface> decompressor;
};

BagUnpacker::BagUnpacker(const std::string& format)
{
    std::lock_guard lock(rosbag2_plugin_mutex());
    impl_ = std::make_unique<Impl>();
    try
    {
        impl_->decompressor = impl_->factory.create_decompressor(format);
    }
    catch (const std::exception&)
    {
        impl_->decompressor.reset();
    }
    if (!impl_->decompressor)
        throw std::runtime_error("the bag is compressed (" + format
                                 + "), and ROS has no plugin for it here");
}

void BagUnpacker::unpack(rosbag2_storage::SerializedBagMessage& message)
{
    impl_->decompressor->decompress_serialized_bag_message(&message);
}

void BagUnpacker::unpack_file(const fs::path& file, const fs::path& folder)
{
    // The result lands beside its source: beside a link, then, not in the folder of the bag.
    const fs::path link = folder / file.filename();
    fs::create_symlink(fs::absolute(file), link);
    impl_->decompressor->decompress_uri(link.string());
    fs::remove(link);
    const fs::path unpacked = folder / file.stem();
    if (!fs::exists(unpacked) || is_cut_off(unpacked))
        throw std::runtime_error(file.string() + " did not come out in full");
}

#else

struct BagUnpacker::Impl
{
};

BagUnpacker::BagUnpacker(const std::string& format)
{
    throw std::runtime_error("the bag is compressed (" + format
                             + "), and Spectra was built without rosbag2_compression. 'ros2 bag "
                               "convert' makes one that is not");
}

void BagUnpacker::unpack(rosbag2_storage::SerializedBagMessage&) {}

void BagUnpacker::unpack_file(const fs::path&, const fs::path&) {}

#endif

BagUnpacker::~BagUnpacker()
{
    std::lock_guard lock(rosbag2_plugin_mutex());
    impl_.reset();
}

// ---------------------------------------------------------------------------
// UnpackedBag
// ---------------------------------------------------------------------------

std::shared_ptr<UnpackedBag> UnpackedBag::of(const std::string& bag_path)
{
    rosbag2_storage::MetadataIo  io;
    rosbag2_storage::BagMetadata metadata;
    std::string                  format;
    const bool                   lone_file = is_compressed_bag_file(bag_path);
    if (lone_file)
    {
        format = "zstd";
    }
    else if (fs::is_directory(bag_path) && io.metadata_file_exists(bag_path))
    {
        metadata = io.read_metadata(bag_path);
        format   = format_of(metadata, "FILE");
    }
    if (format.empty())
        return nullptr;

    // Whoever else wants the same bag waits until it is unpacked.
    static std::mutex                                        mutex;
    static std::map<std::string, std::weak_ptr<UnpackedBag>> known;
    std::lock_guard<std::mutex>                              lock(mutex);
    std::weak_ptr<UnpackedBag>& entry = known[fs::weakly_canonical(bag_path).string()];
    if (std::shared_ptr<UnpackedBag> shared = entry.lock())
        return shared;

    BagUnpacker                  unpacker(format);
    std::shared_ptr<UnpackedBag> bag(new UnpackedBag);
    bag->folder_ = new_temp_folder();
    try
    {
        if (lone_file)
        {
            unpacker.unpack_file(bag_path, bag->folder_);
            bag->path_ = (bag->folder_ / fs::path(bag_path).stem()).string();
        }
        else
        {
            for (std::string& path : metadata.relative_file_paths)
            {
                const fs::path file = fs::path(bag_path) / fs::path(path).filename();
                if (is_plain_storage_file(file))   // the last one of a crashed recording
                    fs::create_symlink(fs::absolute(file), bag->folder_ / file.filename());
                else
                    unpacker.unpack_file(file, bag->folder_);
                path = (is_plain_storage_file(file) ? file.filename() : file.stem()).string();
            }
            for (size_t i = 0; i < metadata.files.size(); ++i)
            {
                if (i < metadata.relative_file_paths.size())
                    metadata.files[i].path = metadata.relative_file_paths[i];
            }
            metadata.compression_format.clear();
            metadata.compression_mode.clear();
            io.write_metadata(bag->folder_.string(), metadata);
            bag->path_ = bag->folder_.string();
        }
    }
    catch (const std::exception& e)
    {
        throw std::runtime_error("the bag is compressed (" + format
                                 + ") and could not be unpacked into " + bag->folder_.string()
                                 + " (TMPDIR chooses another disk): " + e.what());
    }
    entry = bag;
    return bag;
}

UnpackedBag::~UnpackedBag()
{
    std::error_code ec;
    if (!folder_.empty())
        fs::remove_all(folder_, ec);
}

}   // namespace spectra::adapters::ros2
