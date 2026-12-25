// Last pass: the glow (uTex) over the picture as it came in (uSource).
vec4 effect(vec2 uv)
{
    vec4 base = texture(uSource, uv);
    vec3 glow = texture(uTex, uv).rgb * u_strength / 100.0;
    return vec4(min(base.rgb + glow * base.a, vec3(base.a)), base.a);
}
