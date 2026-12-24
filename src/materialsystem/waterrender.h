//=============================================================================//
//
// Purpose: draws the water surface
//
//=============================================================================//
#ifndef WATERRENDER_H
#define WATERRENDER_H
#ifndef DEDICATED
#include "watersim.h"
#include "waterquadtree.h"

#define WATER_WAVE_ATLAS_SIZE 1024
#define WATER_WAVE_ATLAS_BYTES (WATER_WAVE_ATLAS_SIZE * WATER_WAVE_ATLAS_SIZE * 4)

struct WaterBody_s
{
	float mins[3];
	float maxs[3];
	std::vector<WaterPatchInstance_s> patches;
};

struct WaterLevelData_s
{
	std::vector<WaterBody_s> bodies;
	std::vector<unsigned char> waveData; // RGBA8 atlas, may be empty.
	float maxPatchHalfSize = 0.0f;

	float waveSpeed = 200.0f;
	float invWaveScale = 1.0f / 2000.0f;

	// Takes the raw contents of the 3 lumps, the wave data is optional.
	bool Parse(const std::vector<unsigned char>& bodyLump, const std::vector<unsigned char>& patchLump, std::vector<unsigned char>&& waveLump);
};

struct WaterDrawParams_s
{
	float worldToClip[4][4]; // clip = m * v
	float cameraOrigin[3];
	float curTime;

	float opacity;
	float brightness;
	float waveHeight;
	float shoreWaveHeight;

	int drawMode; // 0 = shaded, 1 = normals, 2 = wave data, 3 = level of detail
	bool simulate;
	bool wireframe;
	bool useGameCamera;
};

struct WaterDrawStats_s
{
	unsigned int gridPatches;
	unsigned int flatPatches;
};

//-----------------------------------------------------------------------------
// All methods have to be called from the render thread.
//-----------------------------------------------------------------------------
class CWaterRenderer
{
public:
	bool Init(ID3D11Device* const device, const WaterLevelData_s& level);
	void Shutdown();

	inline bool IsInitialized() const { return m_waterSim.IsInitialized(); }

	// Draws to the render target and depth buffer that are currently bound.
	WaterDrawStats_s Draw(ID3D11DeviceContext* const context, const WaterLevelData_s& level, const WaterDrawParams_s& params);

private:
	bool CreateShaders(ID3D11Device* const device);
	bool CreateBuffers(ID3D11Device* const device);
	bool CreateStates(ID3D11Device* const device);
	bool CreateWaveTexture(ID3D11Device* const device, const WaterLevelData_s& level);

	void SelectPatches(const WaterLevelData_s& level, const WaterDrawParams_s& params);
	ID3D11DepthStencilState* ChooseDepthState(ID3D11DeviceContext* const context, ID3D11DepthStencilView* const depthView) const;

	CWaterSim m_waterSim;

	Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vertexShader;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_pixelShader;

	Microsoft::WRL::ComPtr<ID3D11Buffer> m_frameCB;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_drawCB;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_indexBuffer;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_instanceBuffer;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_instanceView;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_waveView;

	Microsoft::WRL::ComPtr<ID3D11SamplerState> m_wrapSampler;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> m_clampSampler;
	Microsoft::WRL::ComPtr<ID3D11BlendState> m_blendState;
	Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rasterState[2];
	Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthState[2][2]; // [reversed][write]

	std::vector<WaterPatchInstance_s> m_gridPatches;
	std::vector<WaterPatchInstance_s> m_flatPatches;
};

#endif // DEDICATED
#endif // WATERRENDER_H
