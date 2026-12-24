//=============================================================================//
//
// Purpose: draws the water surface
//
// The water is made up of square patches that are split up further near the
// camera. The vertices are placed in the vertex shader, which displaces them with
// the simulated waves, and the shore waves that are baked into the level.
//
//=============================================================================//
#include "core/stdafx.h"
#include "public/bspfile.h"
#include "waterrender.h"

#include "shaders/water/water_vs.h"
#include "shaders/water/water_ps.h"

using Microsoft::WRL::ComPtr;

static constexpr UINT WATER_MAX_PATCHES = 4096;

// World size of one repetition of the simulated waves is the inverse of this.
static constexpr float WATER_SIM_UV_SCALE = 0.002f;

// The engine binds resources from the bottom slots and up, so everything in here
// uses the top ones. Keep in sync with the shaders.
static constexpr UINT WATER_CB_SLOT = 12;
static constexpr UINT WATER_SRV_SLOT = 120;
static constexpr UINT WATER_SAMPLER_SLOT = 14;

static constexpr UINT WATER_CB_COUNT = 2;
static constexpr UINT WATER_SRV_COUNT = 3;
static constexpr UINT WATER_SAMPLER_COUNT = 2;

// Slot of the game's 'CBufCommonPerCamera', and the sizes up to and including
// the camera matrix and the sun direction.
static constexpr UINT GAME_CAMERA_CB_SLOT = 2;
static constexpr UINT GAME_CAMERA_MATRIX_END = 80;
static constexpr UINT GAME_CAMERA_SUN_END = 304;

static constexpr UINT WATER_GRID_INDICES = WATER_LOD_GRID_SIZE * WATER_LOD_GRID_SIZE * 6;
static constexpr UINT WATER_FLAT_INDICES = 6;

struct WaterFrameCB_s
{
	float relativeToClip[4][4];

	float cameraOrigin[3];
	float curTime;

	float waveSpeed;
	float invWaveScale;
	float pad0;
	float simUVScale;

	float displaceFadeStartSqr;
	float displaceFadeEndSqr;
	float waveHeight;
	float shoreWaveHeight;

	float opacity;
	float brightness;
	UINT useGameCamera;
	UINT useGameLight;

	UINT drawMode;
	float pad1[3];
};
static_assert(sizeof(WaterFrameCB_s) == 144);

struct WaterDrawCB_s
{
	UINT gridSize;
	UINT firstInstance;
	UINT pad[2];
};
static_assert(sizeof(WaterDrawCB_s) == 16);

//-----------------------------------------------------------------------------
// Purpose: builds the water bodies from the level's lumps
// Input  : &bodyLump -
//          &patchLump -
//          &&waveLump -
// Output : false if the data isn't valid
//-----------------------------------------------------------------------------
bool WaterLevelData_s::Parse(const std::vector<unsigned char>& bodyLump, const std::vector<unsigned char>& patchLump, std::vector<unsigned char>&& waveLump)
{
	if (bodyLump.empty() || bodyLump.size() % sizeof(dwaterbody_t) || patchLump.size() % sizeof(dwaterpatch_t))
		return false;

	const size_t numBodies = bodyLump.size() / sizeof(dwaterbody_t);
	const size_t numPatches = patchLump.size() / sizeof(dwaterpatch_t);

	if (numBodies > MAX_MAP_WATER_BODIES)
		return false;

	const dwaterbody_t* const mapBodies = reinterpret_cast<const dwaterbody_t*>(bodyLump.data());
	const dwaterpatch_t* const mapPatches = reinterpret_cast<const dwaterpatch_t*>(patchLump.data());

	if (waveLump.size() == WATER_WAVE_ATLAS_BYTES)
		waveData = std::move(waveLump);

	for (size_t i = 0; i < numBodies; i++)
	{
		const dwaterbody_t& mapBody = mapBodies[i];

		if (mapBody.firstPatch < 0 || mapBody.numPatches < 0 || static_cast<size_t>(mapBody.firstPatch) + mapBody.numPatches > numPatches)
			return false;

		// Also catches NaN.
		if (!(mapBody.nodeSize >= 1.0f && mapBody.nodeSize <= 65536.0f))
			return false;

		WaterBody_s& body = bodies.emplace_back();

		for (int j = 0; j < 3; j++)
		{
			body.mins[j] = mapBody.mins[j];
			body.maxs[j] = mapBody.maxs[j];
		}

		body.patches.reserve(mapBody.numPatches);
		maxPatchHalfSize = (std::max)(maxPatchHalfSize, mapBody.nodeSize);

		for (int j = 0; j < mapBody.numPatches; j++)
		{
			const dwaterpatch_t& mapPatch = mapPatches[mapBody.firstPatch + j];
			WaterPatchInstance_s& patch = body.patches.emplace_back();

			for (int k = 0; k < 3; k++)
				patch.center[k] = mapPatch.center[k];

			patch.halfSize = mapBody.nodeSize;
			patch.uvMin[0] = mapPatch.waveUV[0];
			patch.uvMin[1] = mapPatch.waveUV[1];
			patch.uvScale = mapBody.waveUVScale;

			// Patches out in the open have no space in the wave atlas.
			const bool hasWaves = !waveData.empty() && (mapPatch.waveUV[0] != 0.0f || mapPatch.waveUV[1] != 0.0f);
			patch.flags = hasWaves ? WATER_PATCH_HAS_WAVES : 0;
		}
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: remembers the state that gets changed for drawing the water, and puts
//          it back when it goes out of scope. The engine caches what it has bound,
//          so leaving anything behind would break whatever is drawn afterwards.
//-----------------------------------------------------------------------------
class CWaterStateRestore
{
public:
	explicit CWaterStateRestore(ID3D11DeviceContext* const context) : m_context(context)
	{
		context->IAGetInputLayout(&m_inputLayout);
		context->IAGetPrimitiveTopology(&m_topology);
		context->IAGetIndexBuffer(&m_indexBuffer, &m_indexFormat, &m_indexOffset);

		context->VSGetShader(&m_vertexShader, nullptr, nullptr);
		context->HSGetShader(&m_hullShader, nullptr, nullptr);
		context->DSGetShader(&m_domainShader, nullptr, nullptr);
		context->GSGetShader(&m_geometryShader, nullptr, nullptr);
		context->PSGetShader(&m_pixelShader, nullptr, nullptr);

		context->VSGetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, m_buffersVS);
		context->PSGetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, m_buffersPS);
		context->VSGetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, m_resourcesVS);
		context->PSGetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, m_resourcesPS);
		context->VSGetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, m_samplersVS);
		context->PSGetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, m_samplersPS);

		context->RSGetState(&m_rasterState);
		context->OMGetBlendState(&m_blendState, m_blendFactor, &m_sampleMask);
		context->OMGetDepthStencilState(&m_depthState, &m_stencilRef);
	}

	~CWaterStateRestore()
	{
		m_context->IASetInputLayout(m_inputLayout.Get());
		m_context->IASetPrimitiveTopology(m_topology);
		m_context->IASetIndexBuffer(m_indexBuffer.Get(), m_indexFormat, m_indexOffset);

		m_context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
		m_context->HSSetShader(m_hullShader.Get(), nullptr, 0);
		m_context->DSSetShader(m_domainShader.Get(), nullptr, 0);
		m_context->GSSetShader(m_geometryShader.Get(), nullptr, 0);
		m_context->PSSetShader(m_pixelShader.Get(), nullptr, 0);

		m_context->VSSetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, m_buffersVS);
		m_context->PSSetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, m_buffersPS);
		m_context->VSSetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, m_resourcesVS);
		m_context->PSSetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, m_resourcesPS);
		m_context->VSSetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, m_samplersVS);
		m_context->PSSetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, m_samplersPS);

		m_context->RSSetState(m_rasterState.Get());
		m_context->OMSetBlendState(m_blendState.Get(), m_blendFactor, m_sampleMask);
		m_context->OMSetDepthStencilState(m_depthState.Get(), m_stencilRef);

		ReleaseAll(m_buffersVS);
		ReleaseAll(m_buffersPS);
		ReleaseAll(m_resourcesVS);
		ReleaseAll(m_resourcesPS);
		ReleaseAll(m_samplersVS);
		ReleaseAll(m_samplersPS);
	}

	CWaterStateRestore(const CWaterStateRestore&) = delete;
	CWaterStateRestore& operator=(const CWaterStateRestore&) = delete;

private:
	template <typename T, size_t N>
	static void ReleaseAll(T* const(&items)[N])
	{
		for (T* const item : items)
			if (item) item->Release();
	}

	ID3D11DeviceContext* const m_context;

	ComPtr<ID3D11InputLayout> m_inputLayout;
	D3D11_PRIMITIVE_TOPOLOGY m_topology{};
	ComPtr<ID3D11Buffer> m_indexBuffer;
	DXGI_FORMAT m_indexFormat{};
	UINT m_indexOffset = 0;

	ComPtr<ID3D11VertexShader> m_vertexShader;
	ComPtr<ID3D11HullShader> m_hullShader;
	ComPtr<ID3D11DomainShader> m_domainShader;
	ComPtr<ID3D11GeometryShader> m_geometryShader;
	ComPtr<ID3D11PixelShader> m_pixelShader;

	ID3D11Buffer* m_buffersVS[WATER_CB_COUNT]{};
	ID3D11Buffer* m_buffersPS[WATER_CB_COUNT]{};
	ID3D11ShaderResourceView* m_resourcesVS[WATER_SRV_COUNT]{};
	ID3D11ShaderResourceView* m_resourcesPS[WATER_SRV_COUNT]{};
	ID3D11SamplerState* m_samplersVS[WATER_SAMPLER_COUNT]{};
	ID3D11SamplerState* m_samplersPS[WATER_SAMPLER_COUNT]{};

	ComPtr<ID3D11RasterizerState> m_rasterState;
	ComPtr<ID3D11BlendState> m_blendState;
	FLOAT m_blendFactor[4]{};
	UINT m_sampleMask = 0;
	ComPtr<ID3D11DepthStencilState> m_depthState;
	UINT m_stencilRef = 0;
};

//-----------------------------------------------------------------------------
// Purpose: replaces the contents of a dynamic buffer
//-----------------------------------------------------------------------------
static bool Water_UpdateBuffer(ID3D11DeviceContext* const context, ID3D11Buffer* const buffer, const void* const data, const size_t size)
{
	D3D11_MAPPED_SUBRESOURCE mapped;

	if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;

	memcpy(mapped.pData, data, size);
	context->Unmap(buffer, 0);

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: creates the shaders
//-----------------------------------------------------------------------------
bool CWaterRenderer::CreateShaders(ID3D11Device* const device)
{
	return SUCCEEDED(device->CreateVertexShader(g_water_vs, sizeof(g_water_vs), nullptr, &m_vertexShader))
		&& SUCCEEDED(device->CreatePixelShader(g_water_ps, sizeof(g_water_ps), nullptr, &m_pixelShader));
}

//-----------------------------------------------------------------------------
// Purpose: creates the constant, index and instance buffers
//-----------------------------------------------------------------------------
bool CWaterRenderer::CreateBuffers(ID3D11Device* const device)
{
	// There is no vertex buffer, the vertex shader works out the positions from
	// the index. The indices for the grid are followed by those of a single quad.
	std::vector<uint16_t> indices;
	indices.reserve(WATER_GRID_INDICES + WATER_FLAT_INDICES);

	const auto addGrid = [&indices](const int gridSize)
	{
		for (int y = 0; y < gridSize; y++)
		{
			for (int x = 0; x < gridSize; x++)
			{
				const int corner = y * (gridSize + 1) + x;
				const int above = corner + gridSize + 1;

				for (const int index : { corner, corner + 1, above, above, corner + 1, above + 1 })
					indices.push_back(static_cast<uint16_t>(index));
			}
		}
	};

	addGrid(WATER_LOD_GRID_SIZE);
	addGrid(1);

	const D3D11_SUBRESOURCE_DATA indexData{ indices.data(), 0, 0 };

	const CD3D11_BUFFER_DESC frameDesc(sizeof(WaterFrameCB_s), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
	const CD3D11_BUFFER_DESC drawDesc(sizeof(WaterDrawCB_s), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
	const CD3D11_BUFFER_DESC indexDesc(static_cast<UINT>(indices.size() * sizeof(uint16_t)), D3D11_BIND_INDEX_BUFFER, D3D11_USAGE_IMMUTABLE);
	const CD3D11_BUFFER_DESC instanceDesc(WATER_MAX_PATCHES * sizeof(WaterPatchInstance_s), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DYNAMIC,
		D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(WaterPatchInstance_s));

	return SUCCEEDED(device->CreateBuffer(&frameDesc, nullptr, &m_frameCB))
		&& SUCCEEDED(device->CreateBuffer(&drawDesc, nullptr, &m_drawCB))
		&& SUCCEEDED(device->CreateBuffer(&indexDesc, &indexData, &m_indexBuffer))
		&& SUCCEEDED(device->CreateBuffer(&instanceDesc, nullptr, &m_instanceBuffer))
		&& SUCCEEDED(device->CreateShaderResourceView(m_instanceBuffer.Get(), nullptr, &m_instanceView));
}

//-----------------------------------------------------------------------------
// Purpose: creates the fixed function states
//-----------------------------------------------------------------------------
bool CWaterRenderer::CreateStates(ID3D11Device* const device)
{
	CD3D11_SAMPLER_DESC wrapDesc(D3D11_DEFAULT);
	wrapDesc.Filter = D3D11_FILTER_ANISOTROPIC;
	wrapDesc.MaxAnisotropy = 8;
	wrapDesc.AddressU = wrapDesc.AddressV = wrapDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;

	const CD3D11_SAMPLER_DESC clampDesc(D3D11_DEFAULT);

	// Only the scene color gets written to, there may be other targets bound.
	CD3D11_BLEND_DESC blendDesc(D3D11_DEFAULT);
	blendDesc.IndependentBlendEnable = TRUE;

	for (D3D11_RENDER_TARGET_BLEND_DESC& target : blendDesc.RenderTarget)
		target.RenderTargetWriteMask = 0;

	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;

	if (FAILED(device->CreateSamplerState(&wrapDesc, &m_wrapSampler))
		|| FAILED(device->CreateSamplerState(&clampDesc, &m_clampSampler))
		|| FAILED(device->CreateBlendState(&blendDesc, &m_blendState)))
		return false;

	for (int i = 0; i < 2; i++)
	{
		CD3D11_RASTERIZER_DESC rasterDesc(D3D11_DEFAULT);
		rasterDesc.CullMode = D3D11_CULL_NONE;
		rasterDesc.FillMode = i ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;

		if (FAILED(device->CreateRasterizerState(&rasterDesc, &m_rasterState[i])))
			return false;

		for (int j = 0; j < 2; j++)
		{
			CD3D11_DEPTH_STENCIL_DESC depthDesc(D3D11_DEFAULT);
			depthDesc.DepthFunc = i ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
			depthDesc.DepthWriteMask = j ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;

			if (FAILED(device->CreateDepthStencilState(&depthDesc, &m_depthState[i][j])))
				return false;
		}
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: creates the texture with the baked shore wave data
//-----------------------------------------------------------------------------
bool CWaterRenderer::CreateWaveTexture(ID3D11Device* const device, const WaterLevelData_s& level)
{
	if (level.waveData.empty())
		return true; // Level doesn't have any shore waves.

	const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM, WATER_WAVE_ATLAS_SIZE, WATER_WAVE_ATLAS_SIZE,
		1, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE);

	const D3D11_SUBRESOURCE_DATA initialData{ level.waveData.data(), WATER_WAVE_ATLAS_SIZE * 4, 0 };
	ComPtr<ID3D11Texture2D> texture;

	return SUCCEEDED(device->CreateTexture2D(&desc, &initialData, &texture))
		&& SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &m_waveView));
}

//-----------------------------------------------------------------------------
// Purpose: creates all resources
// Input  : *device -
//          &level -
// Output : true on success, false otherwise
//-----------------------------------------------------------------------------
bool CWaterRenderer::Init(ID3D11Device* const device, const WaterLevelData_s& level)
{
	if (CreateShaders(device)
		&& CreateBuffers(device)
		&& CreateStates(device)
		&& CreateWaveTexture(device, level)
		&& m_waterSim.Init(device))
		return true;

	Shutdown();
	return false;
}

//-----------------------------------------------------------------------------
// Purpose: releases all resources
//-----------------------------------------------------------------------------
void CWaterRenderer::Shutdown()
{
	*this = CWaterRenderer();
}

//-----------------------------------------------------------------------------
// Purpose: collects the visible patches, ordered from front to back
//-----------------------------------------------------------------------------
void CWaterRenderer::SelectPatches(const WaterLevelData_s& level, const WaterDrawParams_s& params)
{
	m_gridPatches.clear();
	m_flatPatches.clear();

	WaterFrustum_s frustum;
	frustum.Init(params.worldToClip);

	for (const WaterBody_s& body : level.bodies)
	{
		const float mins[3] = { body.mins[0], body.mins[1], body.mins[2] - WATER_MAX_WAVE_DOWN };
		const float maxs[3] = { body.maxs[0], body.maxs[1], body.maxs[2] + WATER_MAX_WAVE_UP };

		if (frustum.IsBoxOutside(mins, maxs))
			continue;

		for (const WaterPatchInstance_s& patch : body.patches)
		{
			const float range = patch.halfSize * WATER_LOD_RANGE_SCALE;

			if (Water_DistanceSqr(patch.center, patch.halfSize, params.cameraOrigin) <= range * range)
			{
				Water_SelectPatches(patch, WATER_LOD_COUNT - 1, frustum, params.cameraOrigin, m_gridPatches);
				continue;
			}

			// The waves have faded out completely over here.
			const float patchMins[3] = { patch.center[0] - patch.halfSize, patch.center[1] - patch.halfSize, patch.center[2] };
			const float patchMaxs[3] = { patch.center[0] + patch.halfSize, patch.center[1] + patch.halfSize, patch.center[2] };

			if (!frustum.IsBoxOutside(patchMins, patchMaxs))
			{
				m_flatPatches.push_back(patch);
				m_flatPatches.back().flags |= WATER_LOD_COUNT;
			}
		}
	}

	const auto isCloser = [&params](const WaterPatchInstance_s& a, const WaterPatchInstance_s& b)
	{
		return Water_DistanceSqr(a.center, 0.0f, params.cameraOrigin) < Water_DistanceSqr(b.center, 0.0f, params.cameraOrigin);
	};

	std::sort(m_gridPatches.begin(), m_gridPatches.end(), isCloser);
	std::sort(m_flatPatches.begin(), m_flatPatches.end(), isCloser);

	if (m_gridPatches.size() > WATER_MAX_PATCHES)
		m_gridPatches.resize(WATER_MAX_PATCHES);

	if (m_flatPatches.size() > WATER_MAX_PATCHES - m_gridPatches.size())
		m_flatPatches.resize(WATER_MAX_PATCHES - m_gridPatches.size());
}

//-----------------------------------------------------------------------------
// Purpose: picks the depth state that goes with what the engine is using
//-----------------------------------------------------------------------------
ID3D11DepthStencilState* CWaterRenderer::ChooseDepthState(ID3D11DeviceContext* const context, ID3D11DepthStencilView* const depthView) const
{
	// The engine uses a reversed depth buffer. Go by the bound state if that one
	// says otherwise, it can also be 'equal' or off which tells nothing.
	bool reversed = true;

	ComPtr<ID3D11DepthStencilState> boundState;
	UINT stencilRef;
	context->OMGetDepthStencilState(&boundState, &stencilRef);

	if (boundState)
	{
		D3D11_DEPTH_STENCIL_DESC stateDesc;
		boundState->GetDesc(&stateDesc);

		if (stateDesc.DepthEnable && (stateDesc.DepthFunc == D3D11_COMPARISON_LESS || stateDesc.DepthFunc == D3D11_COMPARISON_LESS_EQUAL))
			reversed = false;
	}

	D3D11_DEPTH_STENCIL_VIEW_DESC viewDesc;
	depthView->GetDesc(&viewDesc);

	const bool canWrite = !(viewDesc.Flags & D3D11_DSV_READ_ONLY_DEPTH);
	return m_depthState[reversed][canWrite].Get();
}

//-----------------------------------------------------------------------------
// Purpose: checks if the game's camera buffer is bound and holds enough data
//-----------------------------------------------------------------------------
static bool Water_IsGameBufferUsable(ID3D11Buffer* const buffer, const UINT minSize)
{
	if (!buffer)
		return false;

	D3D11_BUFFER_DESC desc;
	buffer->GetDesc(&desc);

	return desc.ByteWidth >= minSize;
}

//-----------------------------------------------------------------------------
// Purpose: simulates and draws the visible water
// Input  : *context -
//          &level -
//          &params -
// Output : the number of patches drawn
//-----------------------------------------------------------------------------
WaterDrawStats_s CWaterRenderer::Draw(ID3D11DeviceContext* const context, const WaterLevelData_s& level, const WaterDrawParams_s& params)
{
	Assert(IsInitialized());

	ComPtr<ID3D11RenderTargetView> colorView;
	ComPtr<ID3D11DepthStencilView> depthView;
	context->OMGetRenderTargets(1, &colorView, &depthView);

	if (!colorView || !depthView)
		return {};

	SelectPatches(level, params);

	if (m_gridPatches.empty() && m_flatPatches.empty())
		return {};

	// Always has to run once, there is nothing to draw with otherwise.
	if (params.simulate || !m_waterSim.HasSimulated())
		m_waterSim.Simulate(context, params.curTime);

	ComPtr<ID3D11Buffer> gameCameraVS, gameCameraPS;
	context->VSGetConstantBuffers(GAME_CAMERA_CB_SLOT, 1, &gameCameraVS);
	context->PSGetConstantBuffers(GAME_CAMERA_CB_SLOT, 1, &gameCameraPS);

	WaterFrameCB_s frame{};

	// The shaders work relative to the camera, bake its origin into the matrix.
	for (int i = 0; i < 4; i++)
	{
		const float(&row)[4] = params.worldToClip[i];

		memcpy(frame.relativeToClip[i], row, sizeof(row));
		frame.relativeToClip[i][3] += row[0] * params.cameraOrigin[0] + row[1] * params.cameraOrigin[1] + row[2] * params.cameraOrigin[2];
	}

	const float displaceRange = level.maxPatchHalfSize * WATER_LOD_RANGE_SCALE;

	memcpy(frame.cameraOrigin, params.cameraOrigin, sizeof(frame.cameraOrigin));
	frame.curTime = params.curTime;
	frame.waveSpeed = level.waveSpeed;
	frame.invWaveScale = level.invWaveScale;
	frame.simUVScale = WATER_SIM_UV_SCALE;
	frame.displaceFadeStartSqr = displaceRange * displaceRange * 0.36f;
	frame.displaceFadeEndSqr = displaceRange * displaceRange;
	frame.waveHeight = params.waveHeight;
	frame.shoreWaveHeight = params.shoreWaveHeight;
	frame.opacity = params.opacity;
	frame.brightness = params.brightness;
	frame.useGameCamera = params.useGameCamera && Water_IsGameBufferUsable(gameCameraVS.Get(), GAME_CAMERA_MATRIX_END);
	frame.useGameLight = params.useGameCamera && Water_IsGameBufferUsable(gameCameraPS.Get(), GAME_CAMERA_SUN_END);
	frame.drawMode = static_cast<UINT>(params.drawMode);

	const UINT gridCount = static_cast<UINT>(m_gridPatches.size());
	const UINT flatCount = static_cast<UINT>(m_flatPatches.size());

	m_gridPatches.insert(m_gridPatches.end(), m_flatPatches.begin(), m_flatPatches.end());

	if (!Water_UpdateBuffer(context, m_frameCB.Get(), &frame, sizeof(frame))
		|| !Water_UpdateBuffer(context, m_instanceBuffer.Get(), m_gridPatches.data(), m_gridPatches.size() * sizeof(WaterPatchInstance_s)))
		return {};

	const CWaterStateRestore restoreState(context);

	ID3D11Buffer* const buffers[WATER_CB_COUNT] = { m_frameCB.Get(), m_drawCB.Get() };
	ID3D11SamplerState* const samplers[WATER_SAMPLER_COUNT] = { m_wrapSampler.Get(), m_clampSampler.Get() };
	ID3D11ShaderResourceView* const resourcesVS[WATER_SRV_COUNT] = { m_instanceView.Get(), m_waterSim.GetDisplacement(), m_waveView.Get() };
	ID3D11ShaderResourceView* const resourcesPS[WATER_SRV_COUNT] = { m_waterSim.GetNormal(), m_waveView.Get(), nullptr };

	context->OMSetDepthStencilState(ChooseDepthState(context, depthView.Get()), 0);
	context->OMSetBlendState(m_blendState.Get(), nullptr, 0xFFFFFFFF);
	context->RSSetState(m_rasterState[params.wireframe].Get());

	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->IASetIndexBuffer(m_indexBuffer.Get(), DXGI_FORMAT_R16_UINT, 0);

	context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
	context->HSSetShader(nullptr, nullptr, 0);
	context->DSSetShader(nullptr, nullptr, 0);
	context->GSSetShader(nullptr, nullptr, 0);
	context->PSSetShader(m_pixelShader.Get(), nullptr, 0);

	context->VSSetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, buffers);
	context->PSSetConstantBuffers(WATER_CB_SLOT, WATER_CB_COUNT, buffers);
	context->VSSetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, resourcesVS);
	context->PSSetShaderResources(WATER_SRV_SLOT, WATER_SRV_COUNT, resourcesPS);
	context->VSSetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, samplers);
	context->PSSetSamplers(WATER_SAMPLER_SLOT, WATER_SAMPLER_COUNT, samplers);

	const WaterDrawCB_s gridDraw{ WATER_LOD_GRID_SIZE, 0, {} };
	const WaterDrawCB_s flatDraw{ 1, gridCount, {} };

	if (gridCount && Water_UpdateBuffer(context, m_drawCB.Get(), &gridDraw, sizeof(gridDraw)))
		context->DrawIndexedInstanced(WATER_GRID_INDICES, gridCount, 0, 0, 0);

	if (flatCount && Water_UpdateBuffer(context, m_drawCB.Get(), &flatDraw, sizeof(flatDraw)))
		context->DrawIndexedInstanced(WATER_FLAT_INDICES, flatCount, WATER_GRID_INDICES, 0, 0);

	return { gridCount, flatCount };
}
