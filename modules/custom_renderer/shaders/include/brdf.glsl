// Shared by the forward and the deferred lighting shader.
// Expanded at build time by glsl_builders; see SCsub.

float D_GGX(float NdotH, float roughness) {
	float a = NdotH * roughness;
	float k = roughness / (1.0 - NdotH * NdotH + a * a);
	float distribution = k * k / PI;
	return clamp(distribution, 0.0, 1.0);
}

float V_GGX(float NdotL, float NdotV, float alpha) {
	float visibility = 0.5 / mix(
			2.0 * NdotL * NdotV, NdotL + NdotV, alpha);
	return clamp(visibility, 0.0, 1.0);
}

float schlick_fresnel(float cosine) {
	float m = 1.0 - cosine;
	float m2 = m * m;
	return m2 * m2 * m;
}
