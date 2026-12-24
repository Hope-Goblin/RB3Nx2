#version 450
// SPDX-License-Identifier: GPL-2.0-only
// Single-sample back-buffer path. Keep the layouts in scene_data.h.
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 texcoord;
layout(location = 2) in vec4 vertexColor;
layout(location = 3) in uvec4 bone;
layout(location = 4) in vec4 weight;
layout(location = 5) in vec3 normal;

layout(set = 0, binding = 1, std430) readonly buffer Matrices {
    mat4 model[];
};
layout(push_constant, std430) uniform DrawState {
    mat4 vp;
    vec4 color;
    vec4 depth;
    uvec4 params;
} pc;

layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 tint;
layout(location = 2) out vec3 highlight;

vec3 unitVector(vec3 x) {
    return x * inversesqrt(max(dot(x, x), 1e-12));
}

// Six RGB irradiance samples, in the game's +X,-X,+Y,-Y,+Z,-Z order.
vec3 boxLight(mat4 a, mat4 b, vec3 n) {
    vec3 hi=max(n,vec3(0)),lo=max(-n,vec3(0));
    return a[0].rgb*hi.x + a[1].rgb*lo.x + a[2].rgb*hi.y +
           a[3].rgb*lo.y + b[0].rgb*hi.z + b[1].rgb*lo.z;
}

// Compact vertex evaluation of the captured RB3 material model. Match
// the game's linear falloff, ambient occlusion, and wrapped skin diffuse.
void lightSurface(uint idx, uint f, vec3 p, vec3 normalWorld) {
    mat4 surface=model[idx],point=model[idx+1],box=model[idx+2],extra=model[idx+3];
    vec3 n=unitVector(normalWorld);
    vec3 eye=unitVector(surface[1].xyz-p);
    vec3 rim=vec3(0.0),diffuse=vec3(0.0);
    float ao=(f&128u)!=0u ? clamp(extra[2].x,0.0,1.0) : 0.0;
    float fill=clamp(1.0+ao*(1.128379*vertexColor.r-1.0),0.0,1.0);
    float key=clamp(1.0+ao*(1.504505*vertexColor.r-1.0),0.0,1.0);
    float facing=clamp(dot(n,eye),0.0,1.0);
    float edge=pow(max(1.0-facing*facing,0.00001),clamp(surface[3].w,0.5,32.0));
    bool skin=(f&8192u)!=0u, hair=(f&16384u)!=0u;
    vec3 wrap=skin ? vec3(.45,.40,.35) : hair ? vec3(.25,.20,.15) : vec3(0.0);
    uint count=(f>>9u)&3u;
    for(uint i=0u;i<count;++i) {
        vec3 delta=point[i].xyz-p;
        float dist=length(delta);
        vec3 dir=delta/max(dist,1e-6);
        float att=clamp(dist*point[i].w+point[i+2].w,0.0,1.0);
        vec3 lc=point[i+2].rgb*(att*(i==0u?key:fill));
        float nl=dot(n,dir);
        diffuse+=lc*clamp(vec3(nl)*(1.0-wrap)+wrap,0.0,1.0);
        if((f&2048u)!=0u && nl>0.0) {
            float gloss=clamp(surface[2].w,1.0,128.0);
            highlight+=surface[2].rgb*lc*pow(clamp(dot(reflect(-eye,n),dir),0.0,1.0),gloss);
        }
        if((f&4096u)!=0u)rim+=lc*(max(-dot(dir,eye),0.0)*edge);
    }
    vec3 ambient=surface[0].rgb;
    vec3 probes=(f&256u)!=0u?boxLight(box,extra,n):vec3(0.0);
    if((f&1u)!=0u && !skin)
        diffuse=pc.color.rgb*(probes+diffuse)+vertexColor.rgb*ambient;
    else
        diffuse=pc.color.rgb*((ambient+probes)*fill+diffuse);
    if((f&4096u)!=0u && !hair) {
        if((f&256u)!=0u)rim+=boxLight(box,extra,-eye)*edge*fill;
        rim*=clamp(surface[3].rgb,0.0,2.0);
        diffuse*=1.0+0.30*rim;
        highlight+=0.70*rim;
    }
    // Some light types and passes have no available map. Keep their
    // albedo legible without replacing the game's changing light colours.
    tint.rgb=clamp(diffuse,0.20*tint.rgb,vec3(2.5));
    highlight=clamp(highlight,0.0,0.65);
}

void main() {
    uint base = pc.params.x;
    uint count = pc.params.y;
    uint flags = pc.params.z;
    vec4 p = vec4(position, 1.0);
    vec3 world = vec3(0.0);
    vec3 nrm = vec3(0.0);
    bool lit=(flags & 64u)!=0u;
    bool weighted = false;
    if (count != 0u) {
        for (int k = 0; k < 4; ++k) {
            if (weight[k] <= 0.0) continue;
            uint index = bone[k] < count ? bone[k] : 0u;
            mat4 transform=model[base+index];
            world += (transform * p).xyz * weight[k];
            if(lit)nrm += (mat3(transform)*normal)*weight[k];
            weighted = true;
        }
    }
    // A skinned mesh may include vertices with no weights. They follow
    // bone zero, which is also where a rigid mesh keeps its world matrix.
    if (!weighted) {
        world = (model[base] * p).xyz;
        if(lit)nrm=mat3(model[base])*normal;
    }

    vec4 clip = pc.vp * vec4(world, 1.0);
    // Vulkan's viewport has positive height. The game measures mesh pixel
    // centres at integer positions, DrawRect at half-integer positions.
    clip.y = -clip.y;
    if (pc.params.w != 0u) {
        vec2 extent = vec2(pc.params.w & 65535u, pc.params.w >> 16);
        clip.xy += clip.w / extent;
    }
    // Same kNearW / W depth as mesh.hlsl, remapped for layered cameras.
    clip.z = 0.001 * (pc.depth.x * clip.w + pc.depth.y + pc.depth.z * clip.z);
    gl_Position = clip;
    uv = texcoord;
    if ((flags & 32u) != 0u) {
        mat4 gen = model[base + max(count, 1u)];
        uv = (gen * vec4(texcoord, 0.0, 1.0)).xy;
    }
    tint = (flags & 1u) != 0u ? pc.color * vertexColor : pc.color;
    highlight=vec3(0.0);
    if(lit && dot(nrm,nrm)>1e-10)
        lightSurface(base+max(count,1u)+uint((flags&32u)!=0u),flags,world,nrm);
}
