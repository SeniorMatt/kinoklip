// Author: Fernando Kuteken
// License: MIT
// Description: A flower shape with several petals grows to reveal the incoming image
// Tags: shape, wipe, polar

#define PI 3.14159265359

vec4 transition (vec2 uv) {
  
  vec2 q = (uv - vec2(0.5, 0.5)) * vec2(ratio, 1.0);
  float angle = atan(q.y, q.x) - 0.5 * PI;
  float normalized = (angle + 1.5 * PI) * (2.0 * PI);
  
  float radius = (cos(float(u_segments) * angle) + 4.0) / 4.0;
  float difference = length((uv - vec2(0.5, 0.5)) * vec2(ratio, 1.0)) * 0.70710678 / (0.5 * length(vec2(ratio, 1.0)));
  
  if (difference > radius * progress)
    return getFromColor(uv);
  else
    return getToColor(uv);
}
