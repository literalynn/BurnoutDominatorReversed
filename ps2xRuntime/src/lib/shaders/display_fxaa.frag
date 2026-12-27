#version 450
// FXAA in its console form, as the OpenGL window's (post_filter.cpp): keep both the same.
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main()
{
    vec2 texelSize = 1.0 / vec2(textureSize(picture, 0));
    vec3 m = texture(picture, uv).rgb;
    vec3 nw = texture(picture, uv + vec2(-1.0, -1.0) * texelSize).rgb;
    vec3 ne = texture(picture, uv + vec2(1.0, -1.0) * texelSize).rgb;
    vec3 sw = texture(picture, uv + vec2(-1.0, 1.0) * texelSize).rgb;
    vec3 se = texture(picture, uv + vec2(1.0, 1.0) * texelSize).rgb;
    float lm = luma(m), lnw = luma(nw), lne = luma(ne), lsw = luma(sw), lse = luma(se);
    float lowest = min(lm, min(min(lnw, lne), min(lsw, lse)));
    float highest = max(lm, max(max(lnw, lne), max(lsw, lse)));
    vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));
    float reduce = max((lnw + lne + lsw + lse) * (0.25 / 8.0), 1.0 / 128.0);
    float scale = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * scale, vec2(-8.0), vec2(8.0)) * texelSize;
    vec3 a = 0.5 * (texture(picture, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                    texture(picture, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(picture, uv - dir * 0.5).rgb +
                               texture(picture, uv + dir * 0.5).rgb);
    float lb = luma(b);
    color = vec4((lb < lowest || lb > highest) ? a : b, 1.0);
}
