Texture2D scene : register(t0);
SamplerState sceneSampler : register(s0);

cbuffer Scope : register(b0)
{
    // Eye frustum in the optic's coordinate system (Y forward, Z up).
    float4 rayRight;   // w = magnification
    float4 rayUp;
    float4 rayForward; // w = angular field stop (tangent)
    float4 pupil;      // xyz = eye relative to eyepiece, w = lens radius
    float4 rear;       // xyz = entrance in reticle space, w = clear radius
    float4 captureRight;
    float4 captureUp;
    float4 captureForward;
};

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float3 ray = rayForward.xyz + (2 * uv.x - 1) * rayRight.xyz + (1 - 2 * uv.y) * rayUp.xyz;
    float2 slope = ray.xz / max(ray.y, 0.001);
    float2 lens = (pupil.xz - pupil.y * slope) / pupil.w;
    float2 opening = (pupil.xz - rear.xz + (rear.y - pupil.y) * slope) / rear.w;
    float angle = length(slope);
    float pixel = max(fwidth(slope.x), fwidth(slope.y));
    clip(min(ray.y, 1 - max(dot(lens, lens), dot(opening, opening))));

    // The image and reticle are collimated. Only their intersection with
    // the physical aperture moves when the eye shifts sideways.
    float3 sceneRay = float3(slope.x, rayRight.w, slope.y);
    float2 sampleUV = 0.5 + float2(dot(captureRight.xyz, sceneRay), -dot(captureUp.xyz, sceneRay))
        / dot(captureForward.xyz, sceneRay);
    float3 color = scene.SampleLevel(sceneSampler, sampleUV, 0).rgb;
    float2 p = abs(slope);
    float cross = max(p.x, p.y);
    float reticle = 1 - smoothstep(0.0007, 0.0007 + pixel, min(p.x, p.y));
    reticle *= smoothstep(0.008, 0.011, cross) * (1 - smoothstep(0.085, 0.09, cross));
    color = lerp(color, 0.01, reticle);
    color = lerp(color, float3(1, 0.07, 0.015), 1 - smoothstep(0.002, 0.002 + pixel, angle));

    float field = 1 - smoothstep(0.88, 1, angle / rayForward.w);
    float rim = 1 - smoothstep(0.92, 1, max(length(lens), length(opening)));
    return float4(color * field * rim, 1);
}
