#pragma once

#include "Component.h"
#include "Renderer.h"
#include <memory>
#include <string>
#include <cereal/types/base_class.hpp>
#include <cereal/types/polymorphic.hpp>

class Light;

class SkyDome : public Component {
	friend class cereal::access;

public:
	enum class SkyMode : int {
		Texture    = 0, // Traditional equirectangular / panoramic texture dome
		Procedural = 1  // Procedural Sky (Atmosphere Scattering + Sun + Domain-Warped FBM Clouds)
	};

private:
	// Sky Mode Selection
	int   _skyMode          = static_cast<int>(SkyMode::Texture);
	bool  _enableClouds     = true;
	bool  _enableAtmosphere = true; // Phase 2: Rayleigh + Mie + Direct Sun Disk
	bool  _animateInEditor  = true;
	float _time             = 0.0f;

	// Phase 1: Fallback Gradient Sky & Horizon Fog Parameters
	XMFLOAT3 _skyBaseColor       = { 0.09f, 0.28f, 0.68f }; // Zenith deep sky blue (used when Atmosphere OFF)
	XMFLOAT3 _horizonColor       = { 0.72f, 0.86f, 0.98f }; // Horizon / Fog tint (used when Atmosphere OFF)
	float    _horizonFogDensity  = 0.00003f;                // Exponential fog falloff along cloud plane
	float    _horizonFogStrength = 0.85f;                   // Blend strength into horizon color
	float    _skyExposureScale   = 1.0f;                    // Additional sky brightness multiplier

	// Phase 1: Procedural Domain-Warped FBM Cloud Parameters
	XMFLOAT3 _cloudColor          = { 1.00f, 1.00f, 1.00f }; // Sunlit cloud top/edge albedo
	XMFLOAT3 _cloudShadowColor    = { 0.44f, 0.52f, 0.66f }; // Cloud underside / thick shadow tint
	float    _cloudOpacity        = 1.00f;                   // Overall cloud alpha multiplier
	float    _cloudShadowContrast = 0.45f;                   // Volumetric shading depth
	float    _cloudAltitude       = 700.0f;                  // Cloud plane height above eye
	float    _cloudScale          = 0.0020f;                 // World-space FBM spatial frequency
	float    _cloudWarpStrength   = 2.0f;                    // Domain warping distortion strength
	float    _cloudSpeed          = 0.35f;                   // Wind drift & evolution speed
	float    _cloudWindDirDeg     = 25.0f;                   // Cloud drift direction in degrees
	float    _cloudGain           = 2.4f;                    // Noise contrast multiplier
	float    _cloudBias           = -0.15f;                  // Coverage offset (-1: clear .. +1: overcast)

	// Phase 2: Physical Atmospheric Scattering (Rayleigh + Mie + Sun) & Light Sync
	float _atmosphereThickness = 0.05f;    // Optical thickness ratio (0.01..0.30)
	float _rayleighStrength    = 0.28f;    // Rayleigh sky scattering intensity
	float _mieG                = 0.990f;   // Mie forward scattering anisotropy g (0.70..0.998)
	float _mieStrength         = 0.65f;    // Mie solar halo brightness
	float _sunAngularRadiusDeg = 1.00f;    // Sun disk apparent angular radius in degrees (0.2..5.0)
	float _sunDiskIntensity    = 10.0f;    // Sun disk HDR intensity
	float _sunElevationDeg     = 45.0f;    // Sun elevation angle synced with scene directional Light (-15..90 deg)
	float _sunAzimuthDeg       = 0.0f;     // Sun azimuth angle synced with scene directional Light (-180..180 deg)

	// Phase 3: Environment Mapping (IBL), Aerial Distance Fog & Dynamic Light Color Sync
	float _iblStrength         = 0.45f;    // Specular environment reflection intensity (Procedural & Texture)
	float _skyAmbientStrength  = 0.50f;    // Diffuse sky hemisphere irradiance blend into PBR ambient
	bool  _autoSyncLightColor  = true;     // Automatically tint scene Light Diffuse/Ambient from sun altitude
	bool  _enableAerialFog     = false;    // Scene-wide exponential distance fog tinted by horizon sky
	float _aerialFogDensity    = 0.0025f;  // Exponential aerial fog density (1/m)
	float _aerialFogMaxOpacity = 0.85f;    // Maximum fog blend cap [0..1]

	// GPU Unit Sphere Mesh for infinite-distance SkyDome rendering
	std::unique_ptr<VERTEX_BUFFER> _vertexBuffer;
	std::unique_ptr<INDEX_BUFFER>  _indexBuffer;
	unsigned int _vertexCount = 0;
	unsigned int _indexCount  = 0;

	void BuildSphereMesh();
	SKY_BUFFER BuildSkyBuffer() const;
	Light* FindSceneLight() const;
	void SyncSunAnglesFromLight();
	void ApplySunAnglesToLight();
	void SyncLightColorsFromSun();

public:
	SkyDome() = default;
	virtual ~SkyDome() = default;

	void Awake() override;
	void OnDestroy() override;
	void Update() override;
	void Render() const override;
	void ShowUI() override;

	// Dedicated background sky pass (invoked right after Deferred Lighting, before Forward transparents)
	void RenderSky() const;
	static void RenderActiveSky();

	int GetSkyMode() const { return _skyMode; }
	void SetSkyMode(int mode) { _skyMode = mode; }

	std::string GetComponentName() override { return "SkyDome"; }

	template <class Archive>
	void serialize(Archive& ar) {
		ar(cereal::base_class<Component>(this));
		try { ar(cereal::make_nvp("SkyMode", _skyMode)); } catch (...) {}
		try { ar(cereal::make_nvp("EnableClouds", _enableClouds)); } catch (...) {}
		try { ar(cereal::make_nvp("EnableAtmosphere", _enableAtmosphere)); } catch (...) {}
		try { ar(cereal::make_nvp("AnimateInEditor", _animateInEditor)); } catch (...) {}
		try {
			ar(cereal::make_nvp("SkyBaseColorR", _skyBaseColor.x));
			ar(cereal::make_nvp("SkyBaseColorG", _skyBaseColor.y));
			ar(cereal::make_nvp("SkyBaseColorB", _skyBaseColor.z));
			ar(cereal::make_nvp("HorizonColorR", _horizonColor.x));
			ar(cereal::make_nvp("HorizonColorG", _horizonColor.y));
			ar(cereal::make_nvp("HorizonColorB", _horizonColor.z));
		} catch (...) {}
		try { ar(cereal::make_nvp("HorizonFogDensity", _horizonFogDensity)); } catch (...) {}
		try { ar(cereal::make_nvp("HorizonFogStrength", _horizonFogStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("SkyExposureScale", _skyExposureScale)); } catch (...) {}
		try {
			ar(cereal::make_nvp("CloudColorR", _cloudColor.x));
			ar(cereal::make_nvp("CloudColorG", _cloudColor.y));
			ar(cereal::make_nvp("CloudColorB", _cloudColor.z));
			ar(cereal::make_nvp("CloudShadowColorR", _cloudShadowColor.x));
			ar(cereal::make_nvp("CloudShadowColorG", _cloudShadowColor.y));
			ar(cereal::make_nvp("CloudShadowColorB", _cloudShadowColor.z));
		} catch (...) {}
		try { ar(cereal::make_nvp("CloudOpacity", _cloudOpacity)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudShadowContrast", _cloudShadowContrast)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudAltitude", _cloudAltitude)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudScale", _cloudScale)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudWarpStrength", _cloudWarpStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudSpeed", _cloudSpeed)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudWindDirDeg", _cloudWindDirDeg)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudGain", _cloudGain)); } catch (...) {}
		try { ar(cereal::make_nvp("CloudBias", _cloudBias)); } catch (...) {}
		try { ar(cereal::make_nvp("AtmosphereThickness", _atmosphereThickness)); } catch (...) {}
		try { ar(cereal::make_nvp("RayleighStrength", _rayleighStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("MieG", _mieG)); } catch (...) {}
		try { ar(cereal::make_nvp("MieStrength", _mieStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("SunAngularRadiusDeg", _sunAngularRadiusDeg)); } catch (...) {}
		try { ar(cereal::make_nvp("SunDiskIntensity", _sunDiskIntensity)); } catch (...) {}
		try { ar(cereal::make_nvp("SunElevationDeg", _sunElevationDeg)); } catch (...) {}
		try { ar(cereal::make_nvp("SunAzimuthDeg", _sunAzimuthDeg)); } catch (...) {}
		try { ar(cereal::make_nvp("IBLStrength", _iblStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("SkyAmbientStrength", _skyAmbientStrength)); } catch (...) {}
		try { ar(cereal::make_nvp("AutoSyncLightColor", _autoSyncLightColor)); } catch (...) {}
		try { ar(cereal::make_nvp("EnableAerialFog", _enableAerialFog)); } catch (...) {}
		try { ar(cereal::make_nvp("AerialFogDensity", _aerialFogDensity)); } catch (...) {}
		try { ar(cereal::make_nvp("AerialFogMaxOpacity", _aerialFogMaxOpacity)); } catch (...) {}
	}
};
