// A point parameter arrives as a vec2 in uv coordinates.
vec4 effect(vec2 uv)
{
    vec4 c = texture(uTex, uv);
    // Distances in pixels, so the light is round whatever the shape of the picture.
    float away = length((uv - u_center) * uResolution) / uResolution.y;
    float radius = u_size / 100.0;
    float shade = smoothstep(radius, radius * 1.5 + 0.001, away) * u_darkness / 100.0;
    return vec4(c.rgb * (1.0 - shade), c.a);
}
