// An "image" parameter is read with input_<key>(uv), a "mask" one with mask_<key>(uv).
// Nothing chosen: the picture is transparent and the mask is 1 everywhere.
vec4 effect(vec2 uv)
{
    vec4 base = texture(uTex, uv);
    vec4 top = input_picture(uv) * (u_amount / 100.0) * mask_where(uv);
    return top + base * (1.0 - top.a); // premultiplied "over"
}
