#version 450

layout(location = 0) noperspective in vec2 v_pos;
layout(location = 1) noperspective in float v_half_width;
layout(location = 2) flat in float v_length;
layout(location = 3) in vec4 v_color;
layout(location = 4) flat in uint v_core;

layout(location = 0) out vec4 out_color;

void main() {
    // Distance to the segment; beyond its ends this rounds the caps, which also
    // closes the joints of a strip.
    float past = max(max(-v_pos.x, v_pos.x - v_length), 0.0);
    float d    = length(vec2(past, v_pos.y));
    if (v_core != 0u) {
        // This pass writes depth, so it has no soft edge: that would hide the next
        // segment behind nearly transparent pixels.
        if (d > v_half_width)
            discard;
        out_color = v_color;
        return;
    }
    float a    = v_color.a * (1.0 - smoothstep(v_half_width - 0.5, v_half_width + 0.5, d));
    if (a < 0.004)
        discard;
    out_color = vec4(v_color.rgb, a);
}
