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
    float4 display;    // HUD tint, distance in metres (negative for ACOG)
    float4 crosshair;  // HUD line colour
};

// Compact four-column readout. Each hex digit describes a row, top first.
static const uint digits[10] = {
    0x6999996, 0x2622227, 0x691248f, 0xe11611e, 0x999f111,
    0xf88e11e, 0x688e996, 0xf112244, 0x6996996, 0x6997116
};

float glyph(uint bits, float2 p)
{
    if (any(p < 0) || p.x >= 4 || p.y >= 7)
        return 0;
    return (bits >> (27u - 4u * (uint)p.y - (uint)p.x)) & 1u;
}

float readout(float2 p, bool range, float aa)
{
    if (range && display.w == 0)
    {
        float2 ring = float2(abs(p.x) - 2, p.y - 3.5);
        return 1 - smoothstep(0.35, 0.75, abs(length(ring) - 2));
    }

    // Select one glyph before filtering its edges. The decimal point
    // occupies a narrower column than a digit.
    uint bits = 0;
    if (range)
    {
        uint dm = (uint)round(display.w * 10);
        if (p.x >= 4.5)
        {
            // Lower-case m, with three stems.
            float2 q = abs(p - float2(7.5, 4.5));
            float stem = min(q.x, abs(q.x - 2));
            float bar = max(abs(p.y - 2.5), q.x - 1.5);
            float d = max(q.y - 2, min(stem, bar));
            return 1 - smoothstep(0.5 - aa * 0.4, 0.5 + aa * 0.4, d);
        }
        else if (p.x >= -0.5) bits = digits[dm % 10];
        else if (p.x >= -2.5) { bits = 0x0000001; p.x += 5; }
        else
        {
            uint column = (uint)clamp(floor((-p.x - 2.5) / 5), 0, 2);
            uint value = dm / (column == 0 ? 10 : (column == 1 ? 100 : 1000));
            bits = column == 0 || value > 0 ? digits[value % 10] : 0;
            p.x += 7 + column * 5;
        }
    }
    else
    {
        uint zoom = (uint)rayRight.w;
        if (p.x >= 4.5)
        {
            float2 q = abs(p - float2(7, 3.5));
            float d = max(abs(q.x - q.y) * 0.707, max(q.x, q.y) - 1.6);
            return 1 - smoothstep(0.5 - aa * 0.4, 0.5 + aa * 0.4, d);
        }
        else if (p.x >= -0.5) bits = digits[zoom % 10];
        else if (zoom == 10) { bits = digits[1]; p.x += 5; }
    }
    float e = min(0.35, aa * 0.25);
    return (glyph(bits, p + float2(e,e)) + glyph(bits, p - float2(e,e))
        + glyph(bits, p + float2(e,-e)) + glyph(bits, p - float2(e,-e))) * 0.25;
}

float3 sniperReticle(float3 color, float2 slope, float pixel)
{
    // Match the HUD's interrupted posts, open centre and longer left gap.
    // Keep angular size fixed as magnification and eye relief change.
    float2 p = slope / 0.145;
    float aa = pixel / 0.145;
    float axis = min(abs(p.x), abs(p.y));
    float along = max(abs(p.x), abs(p.y));
    float start = p.x < -abs(p.y) ? 0.47 : 0.36;
    float width = lerp(0.003, 0.008, saturate((along - start) * 9));
    float post = smoothstep(start, start + aa, along) * (1 - smoothstep(width, width + aa, axis));
    color = lerp(color, 0.01, post);
    float fine = (1 - smoothstep(0.0015, 0.0015 + aa, axis))
        * smoothstep(0.012, 0.012 + aa, along) * (1 - smoothstep(0.064, 0.064 + aa, along));
    color = lerp(color, crosshair.rgb, fine);

    // The left readout sits in the break in the post. Distance is below centre.
    bool range = p.y < -0.18;
    float cell = range ? 0.013 : 0.011;
    float2 origin = range ? float2(display.w > 0 ? 0.045 : 0, -0.234) : float2(-0.237, 0.0385);
    float2 pos = (p - origin) * float2(1, -1) / cell;
    float left = range ? (display.w == 0 ? -5 : -18) : (rayRight.w == 10 ? -6 : -1);
    float right = range ? (display.w == 0 ? 5 : 11) : 10;
    [branch] if (pos.x > left && pos.x < right && pos.y > -1 && pos.y < 8)
    {
        float ink = readout(pos, range, aa / cell);
        color = lerp(color * 0.72, display.rgb, ink);
    }
    return color;
}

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
    [branch] if (display.w >= 0)
        color = sniperReticle(color, slope, pixel);
    else
    {
        float2 p = abs(slope);
        float cross = max(p.x, p.y);
        float reticle = 1 - smoothstep(0.0007, 0.0007 + pixel, min(p.x, p.y));
        reticle *= smoothstep(0.008, 0.011, cross) * (1 - smoothstep(0.085, 0.09, cross));
        color = lerp(color, 0.01, reticle);
        color = lerp(color, float3(1, 0.07, 0.015), 1 - smoothstep(0.002, 0.002 + pixel, angle));
    }

    float field = 1 - smoothstep(0.88, 1, angle / rayForward.w);
    float rim = 1 - smoothstep(0.92, 1, max(length(lens), length(opening)));
    return float4(color * field * rim, 1);
}
