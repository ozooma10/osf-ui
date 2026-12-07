// Fullscreen triangle, with UV (0,0) at the top left.
struct Output { float4 position : SV_Position; float2 uv : TEXCOORD0; };

Output main(uint id : SV_VertexID)
{
    Output output;
    output.uv = float2((id << 1) & 2, id & 2);
    output.position = float4(output.uv.x * 2.0 - 1.0, 1.0 - output.uv.y * 2.0, 0.0, 1.0);
    return output;
}
