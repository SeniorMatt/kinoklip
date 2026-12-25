// One direction of a blur; the pass before it is uTex.
vec4 effect(vec2 uv)
{
    vec2 step = vec2(1.0, 0.0) * max(u_radius * uScale, 0.0) / 4.0 / uResolution;
    vec4 sum = texture(uTex, uv) * 0.2;
    for (int i = 1; i <= 4; ++i) {
        float w = 0.2 - 0.04 * float(i);
        sum += (texture(uTex, uv + step * float(i)) + texture(uTex, uv - step * float(i))) * w;
    }
    return sum;
}
