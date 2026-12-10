
#[compute]
#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rg16f, set = 0, binding = 0) uniform restrict writeonly image2D current_image;

#define M_PI 3.14159265359
#define SAMPLE_COUNT 1024
#define SIZE 128

#define saturate(x) clamp(x, 0, 1)

float radical_inverse_vdc(uint bits) {
	bits = (bits << 16u) | (bits >> 16u);
	bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
	bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
	bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
	bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
	return float(bits) * 2.3283064365386963e-10;
}

vec2 hammersley(uint i, float n) {
	return vec2(float(i) / n, radical_inverse_vdc(i));
}

vec3 importance_sample_ggx(vec2 Xi, vec3 N, float roughness) {
	float a = roughness * roughness;
	float phi = 2.0 * M_PI * Xi.x;
	float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (a * a - 1.0) * Xi.y));
	float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
	vec3 H = vec3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
	vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
	vec3 tangent = normalize(cross(up, N));
	vec3 bitangent = cross(N, tangent);
	return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

float geometry_schlick_ggx(float NdotV, float roughness) {
	float k = roughness * roughness / 2.0;
	return NdotV / max(NdotV * (1.0 - k) + k, 0.000001);
}

float geometry_smith(vec3 N, vec3 V, vec3 L, float roughness) {
	return geometry_schlick_ggx(saturate(dot(N, V)), roughness) *
			geometry_schlick_ggx(saturate(dot(N, L)), roughness);
}

vec2 integrate_brdf(float NdotV, float roughness) {
	vec3 V = vec3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
	vec3 N = vec3(0.0, 0.0, 1.0);
	float A = 0.0;
	float B = 0.0;
	for (uint i = 0U; i < SAMPLE_COUNT; ++i) {
		vec2 Xi = hammersley(i, SAMPLE_COUNT);
		vec3 H = importance_sample_ggx(Xi, N, roughness);
		vec3 L = normalize(2.0 * dot(V, H) * H - V);
		float NdotL = saturate(L.z);
		float NdotH = saturate(H.z);
		float VdotH = saturate(dot(V, H));
		if (NdotL > 0.0) {
			float G = geometry_smith(N, V, L, roughness);
			float GVis = (G * VdotH) / max(NdotH * NdotV, 0.000001);
			float Fc = pow(1.0 - VdotH, 5.0);
			A += Fc * GVis;
			B += GVis;
		}
	}
	return vec2(A, B) / float(SAMPLE_COUNT);
}

void main() {
	ivec2 position = ivec2(gl_GlobalInvocationID.xy);
	float roughness = (float(SIZE - position.y) + 0.5) / SIZE;
	float NdotV = (float(position.x) + 0.5) / SIZE;
	imageStore(current_image, position, vec4(integrate_brdf(NdotV, roughness), 0.0, 1.0));
}
