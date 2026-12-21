#include "render/gpu_command_list.hpp"

namespace spectra
{

void GpuCommandList::bind_pipeline(PipelineHandle handle)
{
    Command cmd{Command::Kind::BindPipeline, {}};
    cmd.args.h[0] = handle.id;
    commands_.push_back(cmd);
}

void GpuCommandList::bind_buffer(BufferHandle handle, uint32_t binding)
{
    Command cmd{Command::Kind::BindBuffer, {}};
    cmd.args.h[0] = handle.id;   // h[0] spans i[0]-i[1]: binding goes to u[2]
    cmd.args.u[2] = binding;
    commands_.push_back(cmd);
}

void GpuCommandList::bind_index_buffer(BufferHandle handle)
{
    Command cmd{Command::Kind::BindIndexBuffer, {}};
    cmd.args.h[0] = handle.id;
    commands_.push_back(cmd);
}

void GpuCommandList::bind_texture(TextureHandle handle, uint32_t binding)
{
    Command cmd{Command::Kind::BindTexture, {}};
    cmd.args.h[0] = handle.id;
    cmd.args.u[2] = binding;
    commands_.push_back(cmd);
}

void GpuCommandList::push_constants(const SeriesPushConstants& pc)
{
    Command cmd{Command::Kind::PushConstants, {}};
    cmd.args.u[0] = static_cast<uint32_t>(push_constants_.size());
    push_constants_.push_back(pc);
    commands_.push_back(cmd);
}

void GpuCommandList::set_viewport(float x, float y, float width, float height)
{
    Command cmd{Command::Kind::SetViewport, {}};
    cmd.args.f[0] = x;
    cmd.args.f[1] = y;
    cmd.args.f[2] = width;
    cmd.args.f[3] = height;
    commands_.push_back(cmd);
}

void GpuCommandList::set_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    Command cmd{Command::Kind::SetScissor, {}};
    cmd.args.i[0] = x;
    cmd.args.i[1] = y;
    cmd.args.u[2] = width;
    cmd.args.u[3] = height;
    commands_.push_back(cmd);
}

void GpuCommandList::set_line_width(float width)
{
    Command cmd{Command::Kind::SetLineWidth, {}};
    cmd.args.f[0] = width;
    commands_.push_back(cmd);
}

void GpuCommandList::draw(uint32_t vertex_count, uint32_t first_vertex)
{
    Command cmd{Command::Kind::Draw, {}};
    cmd.args.u[0] = vertex_count;
    cmd.args.u[1] = first_vertex;
    commands_.push_back(cmd);
}

void GpuCommandList::draw_instanced(uint32_t vertex_count,
                                    uint32_t instance_count,
                                    uint32_t first_vertex,
                                    uint32_t first_instance)
{
    Command cmd{Command::Kind::DrawInstanced, {}};
    cmd.args.u[0] = vertex_count;
    cmd.args.u[1] = instance_count;
    cmd.args.u[2] = first_vertex;
    cmd.args.u[3] = first_instance;
    commands_.push_back(cmd);
}

void GpuCommandList::draw_indexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset)
{
    Command cmd{Command::Kind::DrawIndexed, {}};
    cmd.args.u[0] = index_count;
    cmd.args.u[1] = first_index;
    cmd.args.i[2] = vertex_offset;
    commands_.push_back(cmd);
}

void GpuCommandList::draw_indexed_instanced(uint32_t index_count,
                                            uint32_t instance_count,
                                            uint32_t first_index,
                                            int32_t  vertex_offset,
                                            uint32_t first_instance)
{
    Command cmd{Command::Kind::DrawIndexedInstanced, {}};
    cmd.args.u[0] = index_count;
    cmd.args.u[1] = instance_count;
    cmd.args.u[2] = first_index;
    cmd.args.i[3] = vertex_offset;
    cmd.args.u[4] = first_instance;
    commands_.push_back(cmd);
}

void GpuCommandList::with_backend(std::function<void(Backend&)> fn)
{
    Command cmd{Command::Kind::WithBackend, {}};
    cmd.args.u[0] = static_cast<uint32_t>(functions_.size());
    functions_.push_back(std::move(fn));
    commands_.push_back(cmd);
}

void GpuCommandList::replay(Backend& out) const
{
    for (const Command& cmd : commands_)
    {
        switch (cmd.kind)
        {
            case Command::Kind::BindPipeline:
                out.bind_pipeline(PipelineHandle{cmd.args.h[0]});
                break;
            case Command::Kind::BindBuffer:
                out.bind_buffer(BufferHandle{cmd.args.h[0]}, cmd.args.u[2]);
                break;
            case Command::Kind::BindIndexBuffer:
                out.bind_index_buffer(BufferHandle{cmd.args.h[0]});
                break;
            case Command::Kind::BindTexture:
                out.bind_texture(TextureHandle{cmd.args.h[0]}, cmd.args.u[2]);
                break;
            case Command::Kind::PushConstants:
                out.push_constants(push_constants_[cmd.args.u[0]]);
                break;
            case Command::Kind::SetViewport:
                out.set_viewport(cmd.args.f[0], cmd.args.f[1], cmd.args.f[2], cmd.args.f[3]);
                break;
            case Command::Kind::SetScissor:
                out.set_scissor(cmd.args.i[0], cmd.args.i[1], cmd.args.u[2], cmd.args.u[3]);
                break;
            case Command::Kind::SetLineWidth:
                out.set_line_width(cmd.args.f[0]);
                break;
            case Command::Kind::Draw:
                out.draw(cmd.args.u[0], cmd.args.u[1]);
                break;
            case Command::Kind::DrawInstanced:
                out.draw_instanced(cmd.args.u[0], cmd.args.u[1], cmd.args.u[2], cmd.args.u[3]);
                break;
            case Command::Kind::DrawIndexed:
                out.draw_indexed(cmd.args.u[0], cmd.args.u[1], cmd.args.i[2]);
                break;
            case Command::Kind::DrawIndexedInstanced:
                out.draw_indexed_instanced(cmd.args.u[0],
                                           cmd.args.u[1],
                                           cmd.args.u[2],
                                           cmd.args.i[3],
                                           cmd.args.u[4]);
                break;
            case Command::Kind::WithBackend:
                functions_[cmd.args.u[0]](out);
                break;
        }
    }
}

void GpuCommandList::clear()
{
    commands_.clear();
    push_constants_.clear();
    functions_.clear();
}

size_t GpuCommandList::size() const
{
    return commands_.size();
}

bool GpuCommandList::empty() const
{
    return commands_.empty();
}

}   // namespace spectra