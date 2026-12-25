#version 100
precision mediump float;


attribute vec2 in_position;
attribute vec2 in_texcoord;

varying vec2 r_texcoord;


uniform mat4 u_proj;
uniform mat4 u_model;


void main() {
    gl_Position = u_proj * u_model * vec4(in_position, 0.0, 1.0);
    gl_Position.y = -gl_Position.y;

    r_texcoord = in_texcoord;
    
}