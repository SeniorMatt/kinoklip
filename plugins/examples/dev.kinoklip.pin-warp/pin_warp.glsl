// Each pin has a place on the source picture (u_pin<n>) and where it went (u_to<n>). Every
// pixel looks back by the pins' movements, weighted by how near it is to each of them.
vec2 aspect(vec2 p) { return p * vec2(uResolution.x / uResolution.y, 1.0); }

vec4 effect(vec2 uv)
{
    float power = 2.0 * u_stiffness / 100.0;
    // The frame's border holds still.
    float edge = max(min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y)), 0.0);
    float total = pow(1.0 / (edge + 0.02), power) * 0.01;
    vec2 move = vec2(0.0);
    float w = pow(1.0 / (length(aspect(uv - u_to1)) + 0.001), power);
    move += (u_pin1 - u_to1) * w;
    total += w;
    w = pow(1.0 / (length(aspect(uv - u_to2)) + 0.001), power);
    move += (u_pin2 - u_to2) * w;
    total += w;
    w = pow(1.0 / (length(aspect(uv - u_to3)) + 0.001), power);
    move += (u_pin3 - u_to3) * w;
    total += w;
    vec2 from = uv + move / total;
    if (from.x < 0.0 || from.x > 1.0 || from.y < 0.0 || from.y > 1.0)
        return vec4(0.0);
    return texture(uTex, from);
}
