#version 430 core
flat in vec3 vColor;
flat in vec3 vLogFade;
noperspective in float vAlong;
noperspective in float vLineDist;
out vec4 FragColor;

void main() {
    float alpha = 1.0 - smoothstep(0.5, 1.0, abs(vLineDist));
    vec3 colour = vColor;
    if (vLogFade != vec3(0.0))
        colour *= exp(vLogFade * vAlong); // absorption along the segment
    FragColor = vec4(colour * alpha, 1.0);
}
