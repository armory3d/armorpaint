cbuffer constants {
	float4x4 WVP;
	float4x4 W;
};

struct vert_in {
	float4 pos;
};

struct vert_out {
	float4 pos;
	float3 wpos;
};

vert_out vert(vert_in input) {
	vert_out output;
	output.pos  = constants.WVP * float4(input.pos.xyz, 1.0);
	float4 wp   = constants.W * float4(input.pos.xyz, 1.0);
	output.wpos = wp.xyz;
	return output;
}

float4 frag(vert_out input) {
	return float4(input.wpos, 1.0);
}
