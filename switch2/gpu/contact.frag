#version 450
// SPDX-License-Identifier: GPL-2.0-only
// Compact screen-space contact shading for opaque venue surfaces.
// The source is reverse depth (near/W). Opposing taps cancel a flat
// depth slope. Reject sky, large depth discontinuities and offscreen taps.
layout(set=0,binding=0) uniform sampler2D sceneDepth;
layout(location=0) out vec4 pixel;

float obscurance(ivec2 pos,ivec2 step,ivec2 limit,float invZ) {
    float a=texelFetch(sceneDepth,clamp(pos+step,ivec2(0),limit),0).r*invZ-1.0;
    float b=texelFetch(sceneDepth,clamp(pos-step,ivec2(0),limit),0).r*invZ-1.0;
    float weight=1.0-smoothstep(0.09,0.38,max(abs(a),abs(b)));
    return smoothstep(0.0035,0.037,a+b)*weight;
}
void main() {
    ivec2 pos=ivec2(gl_FragCoord.xy);
    float z=texelFetch(sceneDepth,pos,0).r;
    if(z<=0.0)discard;
    ivec2 limit=textureSize(sceneDepth,0)-1;
    float invZ=1.0/z;
    float tight=obscurance(pos,ivec2(3,0),limit,invZ)+obscurance(pos,ivec2(0,3),limit,invZ);
    float wide=obscurance(pos,ivec2(5,5),limit,invZ)+obscurance(pos,ivec2(5,-5),limit,invZ);
    pixel=vec4(vec3(1.0-tight*0.080-wide*0.050),1.0);
}
