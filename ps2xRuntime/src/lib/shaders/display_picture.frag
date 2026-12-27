#version 450
// The picture, or what the menu draws over it, scaled to the viewport.
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main()
{
    color = texture(picture, uv);
}
