// GpuCommandList records the draw-state calls of a GpuCommandSink and replays
// them into a Backend later: same order, same arguments.  draw_indexed_instanced
// keeps all five of its arguments (no draw_indexed fallback) and push constants
// are copied when they are recorded.

#include <gtest/gtest.h>
#include <string>

#include "render/backend.hpp"
#include "render/gpu_command_list.hpp"

using namespace spectra;

namespace
{

// Backend that logs one text line per draw-state call, so a replay can be
// compared against the same calls issued directly.
class RecordingBackend : public Backend
{
   public:
    bool init(bool) override { return true; }
    void shutdown() override {}
    void wait_idle() override {}
    bool create_surface(void*) override { return true; }
    bool create_swapchain(uint32_t, uint32_t) override { return true; }
    bool recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }

    PipelineHandle create_pipeline(PipelineType) override { return PipelineHandle{1}; }
    BufferHandle   create_buffer(BufferUsage, size_t) override { return BufferHandle{1}; }
    void           destroy_buffer(BufferHandle) override {}
    void           upload_buffer(BufferHandle, const void*, size_t, size_t) override {}
    TextureHandle  create_texture(uint32_t, uint32_t, const uint8_t*) override
    {
        return TextureHandle{1};
    }
    void destroy_texture(TextureHandle) override {}

    bool begin_frame(FrameProfiler*) override { return true; }
    void end_frame(FrameProfiler*) override {}
    void begin_render_pass(const Color&) override {}
    void end_render_pass() override {}

    void bind_pipeline(PipelineHandle handle) override
    {
        log_ += "bind_pipeline " + std::to_string(handle.id) + "\n";
    }
    void bind_buffer(BufferHandle handle, uint32_t binding) override
    {
        log_ += "bind_buffer " + std::to_string(handle.id) + " " + std::to_string(binding) + "\n";
    }
    void bind_index_buffer(BufferHandle handle) override
    {
        log_ += "bind_index_buffer " + std::to_string(handle.id) + "\n";
    }
    void bind_texture(TextureHandle handle, uint32_t binding) override
    {
        log_ += "bind_texture " + std::to_string(handle.id) + " " + std::to_string(binding) + "\n";
    }
    void push_constants(const SeriesPushConstants& pc) override
    {
        log_ +=
            "push color0=" + std::to_string(pc.color[0]) + " color1=" + std::to_string(pc.color[1])
            + " color2=" + std::to_string(pc.color[2]) + " color3=" + std::to_string(pc.color[3])
            + " line_width=" + std::to_string(pc.line_width) + " point_size="
            + std::to_string(pc.point_size) + " data_offset_x=" + std::to_string(pc.data_offset_x)
            + " data_offset_y=" + std::to_string(pc.data_offset_y) + " line_style="
            + std::to_string(pc.line_style) + " marker_type=" + std::to_string(pc.marker_type)
            + " marker_size=" + std::to_string(pc.marker_size) + " opacity="
            + std::to_string(pc.opacity) + " dash0=" + std::to_string(pc.dash_pattern[0])
            + " dash_total=" + std::to_string(pc.dash_total)
            + " dash_count=" + std::to_string(pc.dash_count) + "\n";
    }
    void set_viewport(float x, float y, float width, float height) override
    {
        log_ += "viewport " + std::to_string(x) + " " + std::to_string(y) + " "
                + std::to_string(width) + " " + std::to_string(height) + "\n";
    }
    void set_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override
    {
        log_ += "scissor " + std::to_string(x) + " " + std::to_string(y) + " "
                + std::to_string(width) + " " + std::to_string(height) + "\n";
    }
    void set_line_width(float width) override
    {
        log_ += "line_width " + std::to_string(width) + "\n";
    }
    void draw(uint32_t vertex_count, uint32_t first_vertex) override
    {
        log_ += "draw " + std::to_string(vertex_count) + " " + std::to_string(first_vertex) + "\n";
    }
    void draw_instanced(uint32_t vertex_count,
                        uint32_t instance_count,
                        uint32_t first_vertex,
                        uint32_t first_instance) override
    {
        log_ += "draw_instanced " + std::to_string(vertex_count) + " "
                + std::to_string(instance_count) + " " + std::to_string(first_vertex) + " "
                + std::to_string(first_instance) + "\n";
    }
    void draw_indexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset) override
    {
        log_ += "draw_indexed " + std::to_string(index_count) + " " + std::to_string(first_index)
                + " " + std::to_string(vertex_offset) + "\n";
    }
    void draw_indexed_instanced(uint32_t index_count,
                                uint32_t instance_count,
                                uint32_t first_index,
                                int32_t  vertex_offset,
                                uint32_t first_instance) override
    {
        log_ += "draw_indexed_instanced " + std::to_string(index_count) + " "
                + std::to_string(instance_count) + " " + std::to_string(first_index) + " "
                + std::to_string(vertex_offset) + " " + std::to_string(first_instance) + "\n";
    }

    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }

    const std::string& text() const { return log_; }

   private:
    std::string log_;
};

// Every GpuCommandSink method, once, in a fixed order.  The with_backend
// lambda draws directly, which both a Backend and a replayed list must show.
void issue_every_call(GpuCommandSink& sink)
{
    SeriesPushConstants pc;
    pc.color[0]        = 0.25f;
    pc.color[1]        = 0.5f;
    pc.color[2]        = 0.75f;
    pc.color[3]        = 1.0f;
    pc.line_width      = 2.5f;
    pc.point_size      = 3.5f;
    pc.data_offset_x   = 4.5f;
    pc.data_offset_y   = 5.5f;
    pc.line_style      = 2;
    pc.marker_type     = 1;
    pc.marker_size     = 6.5f;
    pc.opacity         = 0.8f;
    pc.dash_pattern[0] = 4.0f;
    pc.dash_total      = 4.0f;
    pc.dash_count      = 1;

    sink.bind_pipeline(PipelineHandle{7});
    sink.bind_buffer(BufferHandle{11}, 2);
    sink.bind_index_buffer(BufferHandle{13});
    sink.bind_texture(TextureHandle{17}, 1);
    sink.push_constants(pc);
    sink.set_viewport(1.5f, 2.5f, 640.0f, 480.0f);
    sink.set_scissor(3, 4, 100, 200);
    sink.set_line_width(3.25f);
    sink.draw(6);
    sink.draw_instanced(6, 3);
    sink.draw_indexed(12);
    sink.draw_indexed_instanced(12, 3, 5, -2, 4);   // first_instance != 0
    sink.with_backend([](Backend& b) { b.draw(3, 1); });
}

}   // namespace

TEST(GpuCommandList, ReplayMatchesDirectCalls)
{
    RecordingBackend direct;
    issue_every_call(direct);

    GpuCommandList list;
    issue_every_call(list);
    EXPECT_EQ(list.size(), 13u);
    EXPECT_FALSE(list.empty());

    RecordingBackend replayed;
    list.replay(replayed);
    EXPECT_EQ(replayed.text(), direct.text());
}

TEST(GpuCommandList, ClearKeepsWorking)
{
    GpuCommandList list;
    list.draw(1);
    list.draw(2);
    ASSERT_EQ(list.size(), 2u);

    list.clear();
    EXPECT_TRUE(list.empty());

    list.draw(9);
    RecordingBackend out;
    list.replay(out);
    EXPECT_EQ(out.text(), "draw 9 0\n");
}

TEST(GpuCommandList, PushConstantsAreCopied)
{
    SeriesPushConstants pc;
    pc.color[0]        = 0.1f;
    pc.color[1]        = 0.2f;
    pc.color[2]        = 0.3f;
    pc.color[3]        = 0.4f;
    pc.line_width      = 1.5f;
    pc.point_size      = 2.5f;
    pc.data_offset_x   = 3.5f;
    pc.data_offset_y   = 4.5f;
    pc.line_style      = 5;
    pc.marker_type     = 6;
    pc.marker_size     = 7.5f;
    pc.opacity         = 0.85f;
    pc.dash_pattern[0] = 9.5f;
    pc.dash_total      = 10.5f;
    pc.dash_count      = 11;

    GpuCommandList list;
    list.push_constants(pc);

    // Change every recorded field after recording: the replay must show the
    // values the list copied, not the new ones.
    pc.color[0]    = 0.9f;
    pc.line_width  = 99.0f;
    pc.point_size  = 55.0f;
    pc.marker_size = 88.0f;
    pc.opacity     = 0.11f;
    pc.dash_count  = 77;

    RecordingBackend out;
    list.replay(out);
    EXPECT_EQ(
        out.text(),
        "push color0=0.100000 color1=0.200000 color2=0.300000 color3=0.400000 "
        "line_width=1.500000 point_size=2.500000 data_offset_x=3.500000 data_offset_y=4.500000 "
        "line_style=5 marker_type=6 marker_size=7.500000 opacity=0.850000 "
        "dash0=9.500000 dash_total=10.500000 dash_count=11\n");
}