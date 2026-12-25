// Pass 1: what is brighter than the threshold.
vec4 effect(vec2 uv)
{
    vec4 c = texture(uTex, uv);
    float t = u_threshold / 100.0;
    float keep = smoothstep(t, t + 0.1, luma(straight(c)));
    return c * keep;
}
