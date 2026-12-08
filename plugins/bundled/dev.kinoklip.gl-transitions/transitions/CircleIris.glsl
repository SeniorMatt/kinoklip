// Author: Fernando Kuteken
// License: MIT
// Description: The outgoing image closes into a circle over a background color, then the incoming one opens from it
// Tags: circle, iris, shape
// Preview: 0.4

vec4 transition (vec2 uv) {
  
  // ratio (width / height) keeps it a circle on 16:9; scaled so the corners stay at 0.707 as on a square
  float distance = length((uv - vec2(u_centerX, u_centerY)) * vec2(ratio, 1.0)) * 0.70710678 / (0.5 * length(vec2(ratio, 1.0)));
  float radius = sqrt(8.0) * abs(progress - 0.5);
  
  if (distance > radius) {
    return u_backColor;
  }
  else {
    if (progress < 0.5) return getFromColor(uv);
    else return getToColor(uv);
  }
}
