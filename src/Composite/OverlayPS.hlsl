// The pipeline blends this premultiplied BGRA texture over Starfield's UI.
Texture2D overlay : register(t0);
SamplerState samplerState : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return overlay.Sample(samplerState, uv);
}
