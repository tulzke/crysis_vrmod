// ImGui's texture and vertex layout. Only the pointing hand can mask these
// controls. The engine's scene depth can differ between passes and eyes.
Texture2D atlas : register(t0);
SamplerState atlasSampler : register(s0);

cbuffer WeaponHand : register(b0)
{
    float4 projection; // eye centre in pixels, inverse focal length, row depth in metres
    float4 wrist;
    float4 fingers[20]; // wrist-relative chains transformed into this eye, radius in w
};

// Closest points on a bone and the finite eye-to-button segment. Clamping
// both parameters keeps a hand behind the button from cutting a hole in it.
float boneGap(float3 ray, float reach, float3 start, float4 joint)
{
    float3 bone = joint.xyz - start;
    float3 normal = bone - ray * dot(bone, ray);
    float u = saturate(-dot(start, normal) / max(dot(normal, normal), 1e-10));
    float t = clamp(dot(start + bone * u, ray), 0, reach);
    u = saturate(dot(ray * t - start, bone) / max(dot(bone, bone), 1e-10));
    return length(start + bone * u - ray * t) - joint.w;
}

float4 main(float4 position : SV_POSITION, float4 colour : COLOR0, float2 uv : TEXCOORD0) : SV_TARGET
{
    float4 result = colour * atlas.Sample(atlasSampler, uv);
    float2 xy = (position.xy - projection.xy) * projection.z;
    float3 pixel = float3(xy.x, 1, -xy.y) * projection.w;
    float reach = length(pixel);
    float3 ray = pixel / reach;
    float wristDistance = length(wrist.xyz - ray * clamp(dot(ray, wrist.xyz), 0, reach));
    [branch] if (wristDistance > 0.23)
        return result;

    float gap = wristDistance - wrist.w;
    [unroll] for (int finger = 0; finger < 5; ++finger)
    {
        float3 start = wrist.xyz;
        [unroll] for (int i = 0; i < 4; ++i)
        {
            float4 joint = fingers[4 * finger + i];
            gap = min(gap, boneGap(ray, reach, start, joint));
            start = joint.xyz;
        }
    }
    // Soften the transition as the tip passes through the row.
    result.a *= smoothstep(-0.002, 0.002, gap);
    return result;
}
