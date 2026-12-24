#version 450
// SPDX-License-Identifier: GPL-2.0-only
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 tint;
layout(location = 2) in vec3 highlight;
layout(set = 0, binding = 0) uniform sampler2D diffuse;
layout(set = 0, binding = 2) uniform sampler2D smoothDiffuse;
layout(push_constant, std430) uniform DrawState {
    mat4 vp;
    vec4 color;
    vec4 depth;
    uvec4 params;
} pc;
layout(location = 0) out vec4 pixel;

void main() {
    uint flags = pc.params.z;
    // The pipeline calls clockwise front-facing. Apply each captured
    // RS_CULLMODE here without tripling the blend/depth pipeline count.
    if ((flags & (gl_FrontFacing ? 4u : 8u)) != 0u) discard;
    vec4 color = tint;
    if ((flags & 2u) != 0u) {
        bool linearFilter=(flags & 32768u) != 0u;
        vec2 st=uv;
        uint address=(flags>>16u)&7u;
        float coverage=1.0;
        if (address!=0u) {
            // The image can be reused with a different material on the
            // next draw. Keep addressing local to this draw. Avoid mixing
            // opposite atlas edges in the half-texel linear filter band.
            if (address==1u) st=1.0-abs(fract(st*.5)*2.0-1.0);
            vec2 extent=vec2(textureSize(diffuse,0));
            if (address==6u) {
                vec2 inside=linearFilter ? clamp(min(st,1.0-st)*extent+.5,0.0,1.0)
                                         : step(vec2(0),st)-step(vec2(1),st);
                coverage=inside.x*inside.y;
            }
            vec2 halfTexel=.5/extent;
            st=clamp(st,halfTexel,1.0-halfTexel);
        }
        color *= coverage*(linearFilter ? textureLod(smoothDiffuse,st,0.0) : textureLod(diffuse,st,0.0));
    }
    if ((flags & 16u) != 0u && color.a * 255.0 < pc.depth.w) discard;
    color.rgb+=highlight;
    // A singer can catch both spotlights at once. Roll off just the
    // brightest parts of lit performers before the UNORM target clamps
    // separate channels. Leave UI, stage signs and particle blends alone.
    if ((flags & 64u) != 0u && (pc.params.y != 0u || (flags & 24576u) != 0u)) {
        float peak=max(max(color.r,color.g),color.b);
        if (peak > .82) {
            float excess=peak-.82;
            color.rgb*=(.82+.18*excess/(.18+excess))/peak;
        }
    }
    pixel = clamp(color, 0.0, 1.0);
}
