// Mesh files of robot descriptions and markers: STL, OBJ, COLLADA, and the
// library that loads and shares them.  Most of these files come from strangers,
// so malformed input is tested as much as the good one.

#include <bit>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "mesh/mesh_library.hpp"
#include "mesh/mesh_loader.hpp"

using namespace spectra::adapters::ros2;

namespace
{
namespace fs = std::filesystem;

void append_u32(std::string& out, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        out += static_cast<char>((value >> (8 * i)) & 0xFFu);
}

void append_float(std::string& out, float value)
{
    append_u32(out, std::bit_cast<uint32_t>(value));
}

// Triangles in the XY plane, the i-th one at x = i.
std::string binary_stl(uint32_t triangles, const std::string& header = "binary")
{
    std::string out = header;
    out.resize(80, '\0');
    append_u32(out, triangles);
    for (uint32_t i = 0; i < triangles; ++i)
    {
        const auto x = static_cast<float>(i);
        for (const float v : {0.0f, 0.0f, 0.0f, x, 0.0f, 0.0f, x + 1.0f, 0.0f, 0.0f, x, 1.0f, 0.0f})
            append_float(out, v);
        out.append(2, '\0');
    }
    return out;
}

constexpr const char* kAsciiStl = R"(solid part
  facet normal 0 0 1
    outer loop
      vertex 0 0 0
      vertex 2.5e0 0 0
      vertex 0 +1 0
    endloop
  endfacet
endsolid part
)";

// One triangle (1,0,0) (0,2,0) (0,0,3) in a node, with the given asset and
// transform elements.
std::string collada(const std::string& asset,
                    const std::string& node_transform,
                    const std::string& indices = "0 1 2",
                    const std::string& numbers = "1 0 0 0 2 0 0 0 3")
{
    return R"(<?xml version="1.0"?>
<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
<asset>)" + asset
           + R"(</asset>
<library_effects><effect id="red-fx"><profile_COMMON><technique sid="common"><lambert>
<diffuse><color sid="diffuse">1 0 0 1</color></diffuse></lambert></technique></profile_COMMON></effect>
</library_effects>
<library_materials><material id="red"><instance_effect url="#red-fx"/></material></library_materials>
<library_geometries><geometry id="g"><mesh>
<source id="pos"><float_array id="pa" count="9">)"
           + numbers + R"(</float_array><technique_common>
<accessor source="#pa" count="3" stride="3"/></technique_common></source>
<vertices id="v"><input semantic="POSITION" source="#pos"/></vertices>
<triangles material="mat" count="1"><input semantic="VERTEX" source="#v" offset="0"/><p>)"
           + indices + R"(</p></triangles>
</mesh></geometry></library_geometries>
<library_visual_scenes><visual_scene id="s"><node id="n">)"
           + node_transform + R"(
<instance_geometry url="#g"><bind_material><technique_common>
<instance_material symbol="mat" target="#red"/></technique_common></bind_material></instance_geometry>
</node></visual_scene></library_visual_scenes>
<scene><instance_visual_scene url="#s"/></scene></COLLADA>)";
}

constexpr const char* kZUp = "<up_axis>Z_UP</up_axis>";

void expect_vertex(const MeshLoadResult& result, size_t index, double x, double y, double z)
{
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_LT(index, result.data->vertices.size());
    const auto& position = result.data->vertices[index].position;
    EXPECT_NEAR(position[0], x, 1e-5) << "vertex " << index;
    EXPECT_NEAR(position[1], y, 1e-5) << "vertex " << index;
    EXPECT_NEAR(position[2], z, 1e-5) << "vertex " << index;
}

class TempDir
{
   public:
    TempDir()
        : path_(fs::temp_directory_path()
                / ("spectra_mesh_"
                   + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))
    {
        fs::create_directories(path_);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    std::string write(const std::string& name, const std::string& bytes) const
    {
        std::ofstream(path_ / name, std::ios::binary) << bytes;
        return file(name);
    }
    std::string file(const std::string& name) const { return (path_ / name).string(); }
    std::string name() const { return path_.filename().string(); }

   private:
    fs::path path_;
};

MeshState wait_for(const MeshAsset& asset)
{
    for (int i = 0; i < 1000 && asset.state() == MeshState::Loading; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return asset.state();
}
}   // namespace

// ---- STL ----

TEST(StlLoader, ReadsBinaryFiles)
{
    const MeshLoadResult result = parse_stl(binary_stl(3));
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.data->indices.size(), 9u);
    EXPECT_FALSE(result.has_colors);
    EXPECT_EQ(result.data, result.plain);
    EXPECT_DOUBLE_EQ(result.data->bounds.max.x, 3.0);
    EXPECT_FLOAT_EQ(result.data->vertices[0].normal[2], 1.0f);   // the file has zeros
}

TEST(StlLoader, BinaryFileThatStartsWithSolidIsBinary)
{
    const MeshLoadResult result = parse_stl(binary_stl(2, "solid exported by some CAD"));
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.data->indices.size(), 6u);
}

TEST(StlLoader, ReadsAsciiFiles)
{
    const MeshLoadResult result = parse_stl(kAsciiStl);
    expect_vertex(result, 1, 2.5, 0.0, 0.0);
    expect_vertex(result, 2, 0.0, 1.0, 0.0);
}

TEST(StlLoader, TruncatedFilesAreErrors)
{
    const std::string binary = binary_stl(3);
    for (const size_t size : {size_t{0}, size_t{40}, size_t{83}, size_t{84}, binary.size() - 1})
        EXPECT_FALSE(parse_stl(std::string_view(binary).substr(0, size)).ok) << size;

    const std::string ascii = kAsciiStl;
    EXPECT_FALSE(parse_stl(ascii.substr(0, ascii.find("endloop"))).ok);
    EXPECT_FALSE(parse_stl(ascii.substr(0, ascii.find("+1"))).ok);
}

TEST(StlLoader, HugeTriangleCountIsAnErrorNotAnAllocation)
{
    std::string bytes = binary_stl(1);
    for (size_t i = 80; i < 84; ++i)
        bytes[i] = '\xFF';
    const MeshLoadResult result = parse_stl(bytes);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

TEST(StlLoader, TriangleLimitHolds)
{
    MeshLoadOptions options;
    options.max_triangles = 2;
    EXPECT_TRUE(parse_stl(binary_stl(2), options).ok);
    EXPECT_FALSE(parse_stl(binary_stl(3), options).ok);
}

TEST(StlLoader, TrianglesThatAreNotFiniteAreDropped)
{
    std::string nan;
    append_float(nan, std::numeric_limits<float>::quiet_NaN());
    std::string bytes = binary_stl(2);
    bytes.replace(84 + 12, 4, nan);
    const MeshLoadResult result = parse_stl(bytes);
    ASSERT_TRUE(result.ok);
    EXPECT_EQ(result.data->indices.size(), 3u);

    std::string one = binary_stl(1);
    one.replace(84 + 12, 4, nan);
    EXPECT_FALSE(parse_stl(one).ok);   // nothing left
}

// ---- OBJ ----

TEST(ObjLoader, ReadsFacesAndNegativeIndices)
{
    const MeshLoadResult result = parse_obj("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
                                            "f 1 2 3 4\n"
                                            "f -4 -3 -2\n");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.data->indices.size(), 9u);   // the quad is two triangles
    expect_vertex(result, 8, 1.0, 1.0, 0.0);
}

TEST(ObjLoader, UsesNormalsOfTheFile)
{
    const MeshLoadResult result =
        parse_obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 1 0 0\nvt 0 0\nf 1/1/1 2//1 3/1/1\n");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FLOAT_EQ(result.data->vertices[0].normal[0], 1.0f);
}

TEST(ObjLoader, TakesDiffuseColoursFromTheMaterialFile)
{
    const auto read = [](const std::string& name) -> std::optional<std::string>
    {
        if (name != "my parts.mtl")
            return std::nullopt;
        return "newmtl red paint\nKd 1 0 0\nd 0.5\nnewmtl bare\nNs 10\n";
    };
    const MeshLoadResult result = parse_obj("mtllib my parts.mtl\r\n"
                                            "v 0 0 0\r\nv 1 0 0\r\nv 0 1 0\r\n"
                                            "usemtl red paint\r\nf 1 2 3\r\n"
                                            "usemtl bare\r\nf 1 2 3\r\n",
                                            {},
                                            read);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.has_colors);
    EXPECT_TRUE(result.data->transparent);
    EXPECT_EQ(result.data->vertices[0].rgba, 0x800000FFu);
    EXPECT_EQ(result.data->vertices[3].rgba, 0xFFFFFFFFu);
    EXPECT_EQ(result.plain->vertices[0].rgba, 0xFFFFFFFFu);
    EXPECT_FALSE(result.plain->transparent);
}

TEST(ObjLoader, MalformedFilesAreErrors)
{
    const std::string vertices = "v 0 0 0\nv 1 0 0\nv 0 1 0\n";
    for (const char* face : {"f 1 2 4\n",
                             "f 0 1 2\n",
                             "f 1 2 -4\n",
                             "f 1 2 99999999999999999999\n",
                             "f 1 2 x\n",
                             "f 1//1 2//1 3//1\n"})
        EXPECT_FALSE(parse_obj(vertices + face).ok) << face;
    EXPECT_FALSE(parse_obj("v 0 0\n").ok);
    EXPECT_FALSE(parse_obj("").ok);
    EXPECT_FALSE(parse_obj(vertices).ok);   // no faces
}

TEST(ObjLoader, OneFaceCannotExceedTheTriangleLimit)
{
    std::string text = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf";
    for (int i = 0; i < 1000; ++i)
        text += " 1 2 3";
    MeshLoadOptions options;
    options.max_triangles = 100;
    EXPECT_FALSE(parse_obj(text, options).ok);
}

// ---- COLLADA ----

TEST(ColladaLoader, AppliesUnitAndUpAxis)
{
    const MeshLoadResult z_up = parse_collada(collada(kZUp, ""));
    expect_vertex(z_up, 0, 1.0, 0.0, 0.0);
    expect_vertex(z_up, 2, 0.0, 0.0, 3.0);

    // Y up: the file's Y becomes Z, its Z becomes -Y.  Centimetres.
    const std::string    y_up_cm = R"(<unit name="cm" meter="0.01"/><up_axis>Y_UP</up_axis>)";
    const MeshLoadResult y_up    = parse_collada(collada(y_up_cm, ""));
    expect_vertex(y_up, 0, 0.01, 0.0, 0.0);
    expect_vertex(y_up, 1, 0.0, 0.0, 0.02);
    expect_vertex(y_up, 2, 0.0, -0.03, 0.0);

    const MeshLoadResult x_up = parse_collada(collada("<up_axis>X_UP</up_axis>", ""));
    expect_vertex(x_up, 0, 0.0, 0.0, 1.0);

    MeshLoadOptions as_rviz;
    as_rviz.ignore_up_axis = true;
    expect_vertex(parse_collada(collada(y_up_cm, ""), as_rviz), 1, 0.0, 0.02, 0.0);
}

TEST(ColladaLoader, AppliesNodeTransformsInDocumentOrder)
{
    // Scale, then rotate, then translate.
    const MeshLoadResult result =
        parse_collada(collada(kZUp,
                              "<translate>10 0 0</translate><rotate>0 0 1 90</rotate>"
                              "<scale>2 2 2</scale>"));
    expect_vertex(result, 0, 10.0, 2.0, 0.0);
    expect_vertex(result, 1, 6.0, 0.0, 0.0);
    expect_vertex(result, 2, 10.0, 0.0, 6.0);

    const MeshLoadResult matrix =
        parse_collada(collada(kZUp, "<matrix>0 -2 0 10  2 0 0 0  0 0 2 0  0 0 0 1</matrix>"));
    expect_vertex(matrix, 0, 10.0, 2.0, 0.0);
    expect_vertex(matrix, 1, 6.0, 0.0, 0.0);
}

TEST(ColladaLoader, NestedAndInstancedNodesCompose)
{
    std::string text = collada(kZUp, "<translate>1 0 0</translate>");
    // A second root that shows node "n" again, two metres higher.
    text.insert(text.find("</visual_scene>"),
                R"(<node><translate>0 0 2</translate><instance_node url="#n"/></node>)");
    const MeshLoadResult result = parse_collada(text);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.data->vertices.size(), 6u);
    expect_vertex(result, 0, 2.0, 0.0, 0.0);
    expect_vertex(result, 3, 2.0, 0.0, 2.0);
}

TEST(ColladaLoader, ReadsTheDiffuseColourOfTheBoundMaterial)
{
    const MeshLoadResult result = parse_collada(collada(kZUp, ""));
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.has_colors);
    EXPECT_EQ(result.data->vertices[0].rgba, 0xFF0000FFu);
    EXPECT_EQ(result.plain->vertices[0].rgba, 0xFFFFFFFFu);
}

TEST(ColladaLoader, MalformedFilesAreErrors)
{
    EXPECT_FALSE(parse_collada("").ok);
    EXPECT_FALSE(parse_collada("<robot/>").ok);
    EXPECT_FALSE(parse_collada("<COLLADA/>").ok);
    EXPECT_FALSE(parse_collada(collada(kZUp, "", "0 1 3")).ok);            // out of range
    EXPECT_FALSE(parse_collada(collada(kZUp, "", "0 1 4294967295")).ok);   // far out of range
    EXPECT_FALSE(parse_collada(collada(kZUp, "", "0 1 -1")).ok);
    EXPECT_FALSE(parse_collada(collada(kZUp, "", "0 1 2", "1 0 zero")).ok);
    EXPECT_FALSE(parse_collada(collada(kZUp, "<matrix>1 0 0</matrix>")).ok);
    EXPECT_FALSE(parse_collada(collada(kZUp, "<scale>nan 1 1</scale>")).ok);

    std::string missing = collada(kZUp, "");
    missing.replace(missing.find("url=\"#g\""), 8, "url=\"#h\"");
    EXPECT_FALSE(parse_collada(missing).ok);

    const std::string good = collada(kZUp, "");
    EXPECT_FALSE(parse_collada(good.substr(0, good.size() / 2)).ok);
}

TEST(ColladaLoader, NodesThatInstanceThemselvesEnd)
{
    // Each level shows the next one ten times, and the last the first.
    std::string nodes;
    for (int level = 0; level < 12; ++level)
    {
        nodes += "<node id=\"l" + std::to_string(level) + "\">";
        for (int i = 0; i < 10; ++i)
            nodes += "<instance_node url=\"#l" + std::to_string((level + 1) % 12) + "\"/>";
        nodes += "</node>";
    }
    std::string text = collada(kZUp, "");
    text.insert(text.find("</visual_scene>"), nodes);
    EXPECT_FALSE(parse_collada(text).ok);
}

// Flipped and missing bytes must give an error or some mesh, nothing else.
TEST(MeshLoaders, SurviveDamagedFiles)
{
    const std::vector<std::string> files{
        binary_stl(4),
        kAsciiStl,
        "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\nusemtl m\nf 1//1 2//1 3//1\n",
        collada(kZUp, "<rotate>0 0 1 90</rotate>"),
    };
    const auto material = [](const std::string&)
    { return std::optional<std::string>("newmtl m\nKd 1 1 0\n"); };

    std::mt19937 random(1234);
    for (size_t round = 0; round < 4000; ++round)
    {
        std::string    bytes   = files[round % files.size()];
        const uint32_t changes = 1 + random() % 4;
        for (uint32_t i = 0; i < changes && !bytes.empty(); ++i)
        {
            const size_t at = random() % bytes.size();
            switch (random() % 3)
            {
                case 0:
                    bytes[at] = static_cast<char>(random() & 0xFFu);
                    break;
                case 1:
                    bytes.erase(at, 1 + random() % 16);
                    break;
                default:
                    bytes.resize(at);
                    break;
            }
        }
        for (const MeshLoadResult& result :
             {parse_stl(bytes), parse_obj(bytes, {}, material), parse_collada(bytes)})
        {
            EXPECT_EQ(result.ok, result.error.empty());
            EXPECT_EQ(result.ok, result.data != nullptr);
        }
    }
}

// ---- Files and the library ----

TEST(MeshFiles, AreChosenByExtensionAndLimitedInSize)
{
    const TempDir     dir;
    const std::string part = dir.write("part.STL", binary_stl(2));
    EXPECT_TRUE(load_mesh_file(part).ok);
    EXPECT_FALSE(load_mesh_file(dir.write("part.step", "ISO-10303-21;")).ok);
    EXPECT_FALSE(load_mesh_file(dir.file("missing.stl")).ok);
    EXPECT_FALSE(load_mesh_file(dir.file("")).ok);

    MeshLoadOptions options;
    options.max_file_bytes = 100;
    EXPECT_FALSE(load_mesh_file(part, options).ok);

    dir.write("part.mtl", "newmtl m\nKd 0 1 0\n");
    const std::string obj = "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl m\nf 1 2 3\n";
    EXPECT_TRUE(load_mesh_file(dir.write("a.obj", "mtllib part.mtl\n" + obj)).has_colors);
    // Material files are only read next to the OBJ.
    const MeshLoadResult outside =
        load_mesh_file(dir.write("b.obj", "mtllib ../" + dir.name() + "/part.mtl\n" + obj));
    EXPECT_TRUE(outside.ok);
    EXPECT_FALSE(outside.has_colors);
}

TEST(MeshFiles, DevicesAreNotRead)
{
    const TempDir   dir;
    std::error_code ec;
    fs::create_symlink("/dev/zero", dir.file("zero.stl"), ec);
    if (ec)
        GTEST_SKIP() << "no symlinks here";
    EXPECT_FALSE(load_mesh_file(dir.file("zero.stl")).ok);
}

TEST(MeshLibrary, SharesOneAssetPerFile)
{
    const TempDir     dir;
    const std::string uri = "file://" + dir.write("part.stl", binary_stl(2));
    MeshLibrary       library;
    const auto        first  = library.request(uri);
    const auto        second = library.request(uri);
    EXPECT_EQ(first, second);
    ASSERT_EQ(wait_for(*first), MeshState::Ready) << first->error();
    EXPECT_EQ(first->mesh(true).data, second->mesh(false).data);
    EXPECT_EQ(first->mesh(true).id.key, second->mesh(true).id.key);

    // Read again only when asked to.
    dir.write("part.stl", binary_stl(5));
    EXPECT_EQ(library.request(uri), first);
    library.clear();
    const auto third = library.request(uri);
    EXPECT_NE(third, first);
    ASSERT_EQ(wait_for(*third), MeshState::Ready);
    EXPECT_EQ(third->mesh(true).data->indices.size(), 15u);
    EXPECT_NE(third->mesh(true).id.key, first->mesh(true).id.key);
}

TEST(MeshLibrary, FailuresSayWhy)
{
    MeshLibrary library;
    for (const char* uri : {"http://example.com/robot.stl",
                            "package://no_such_package_anywhere/a.stl",
                            "package://broken",
                            "/no/such/file.dae",
                            ""})
    {
        const auto asset = library.request(uri);
        EXPECT_EQ(wait_for(*asset), MeshState::Failed) << uri;
        EXPECT_FALSE(asset->error().empty()) << uri;
    }
    const auto remote = library.request("http://example.com/robot.stl");
    EXPECT_NE(remote->error().find("http"), std::string::npos);
}

TEST(MeshLibrary, CanGoAwayWhileLoading)
{
    const TempDir                                 dir;
    std::vector<std::shared_ptr<const MeshAsset>> assets;
    {
        MeshLibrary library;
        for (int i = 0; i < 20; ++i)
            assets.push_back(
                library.request(dir.write("part" + std::to_string(i) + ".stl", binary_stl(2000))));
    }
    SUCCEED();   // no hang, no crash
}
