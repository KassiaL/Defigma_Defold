#version 140

in mediump vec2 var_uv;
in mediump vec4 var_color;

out mediump vec4 out_fragColor;

uniform mediump sampler2D texture_sampler;

void main()
{
    mediump float coverage = texture(texture_sampler, var_uv).r * var_color.a;
    out_fragColor = vec4(var_color.rgb * coverage, coverage);
}
