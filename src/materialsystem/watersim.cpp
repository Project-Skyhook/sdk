//=============================================================================//
//
// Purpose: FFT water simulation, runs entirely on the GPU
//
// A wave spectrum gets generated once, and is then advanced to the current time
// and run through an inverse FFT each frame to obtain the wave heights. This is
// the simulation the retail game runs since Storm Point; the parameters, passes
// and formats are the same.
//
//=============================================================================//
#include "core/stdafx.h"
#include <random>
#include "watersim.h"

#include "shaders/water/fft_spectrum_cs.h"
#include "shaders/water/fft_component_cs.h"
#include "shaders/water/fft_butterfly_h_cs.h"
#include "shaders/water/fft_butterfly_v_cs.h"
#include "shaders/water/fft_heightfield_cs.h"
#include "shaders/water/fft_normal_cs.h"

static constexpr float WATERSIM_TIME_SCALE = 2.0f;
static constexpr float WATERSIM_TIME_OFFSET = 300.0f;
static constexpr float WATERSIM_AMPLITUDE = 8.0f;
static constexpr float WATERSIM_WIND_ANGLE = 3.141f;
static constexpr float WATERSIM_WIND_SPEED = 120.0f;
static constexpr float WATERSIM_NORMAL_WIDTH = 2000.0f;
static constexpr UINT WATERSIM_PATCH_LENGTH = 1024;

// The engine binds resources from the bottom slots and up, so everything in here
// uses the top ones. Keep in sync with the shaders.
static constexpr UINT WATERSIM_CB_SLOT = 12;
static constexpr UINT WATERSIM_SRV_SLOT = 120;
static constexpr UINT WATERSIM_UAV_SLOT = 6;

static constexpr UINT WATERSIM_CB_COUNT = 2;
static constexpr UINT WATERSIM_SRV_COUNT = 4;
static constexpr UINT WATERSIM_UAV_COUNT = 2;

struct WaterSimStaticCB_s
{
	float windDirection[2];
	float windSpeed;
	float amplitude;
	UINT size;
	UINT patchLength;
	float pixSeparation;
	float pad;
};
static_assert(sizeof(WaterSimStaticCB_s) == 32);

struct WaterSimTimeCB_s
{
	float pad[3];
	float time;
};
static_assert(sizeof(WaterSimTimeCB_s) == 16);

using Microsoft::WRL::ComPtr;

//-----------------------------------------------------------------------------
// Purpose: creates a texture along with its views
//-----------------------------------------------------------------------------
template <typename T>
static bool WaterSim_CreateTexture(ID3D11Device* const device, const UINT width, const UINT height, const DXGI_FORMAT format,
	const UINT mipLevels, const UINT bindFlags, const UINT miscFlags, const void* const data, const UINT texelSize, T& out)
{
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = mipLevels;
	desc.ArraySize = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.Usage = (bindFlags & D3D11_BIND_UNORDERED_ACCESS) ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
	desc.BindFlags = bindFlags;
	desc.MiscFlags = miscFlags;

	D3D11_SUBRESOURCE_DATA initialData{};
	initialData.pSysMem = data;
	initialData.SysMemPitch = width * texelSize;

	if (FAILED(device->CreateTexture2D(&desc, data ? &initialData : nullptr, &out.texture)))
		return false;

	if (FAILED(device->CreateShaderResourceView(out.texture.Get(), nullptr, &out.srv)))
		return false;

	if ((bindFlags & D3D11_BIND_UNORDERED_ACCESS) &&
		FAILED(device->CreateUnorderedAccessView(out.texture.Get(), nullptr, &out.uav)))
		return false;

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: creates the noise the wave spectrum is generated from
//-----------------------------------------------------------------------------
bool CWaterSim::CreateNoiseTextures(ID3D11Device* const device)
{
	// Fixed seed, this way the water is the same for everyone.
	std::mt19937 generator(0);

	const auto randomFloat = [&generator]()
	{
		return static_cast<float>(generator() * (1.0 / 4294967296.0));
	};

	bool hasSpare = false;
	float spare = 0.0f;

	// Marsaglia polar method, every other value is a leftover from the last.
	const auto nextGaussian = [&]()
	{
		if (hasSpare)
		{
			hasSpare = false;
			return spare;
		}

		float u, v, s;
		do
		{
			u = randomFloat() * 2.0f - 1.0f;
			v = randomFloat() * 2.0f - 1.0f;
			s = u * u + v * v;
		} while (s > 1.0f || s == 0.0f);

		const float mul = sqrtf(static_cast<float>(-2.0 * log(static_cast<double>(s)) / static_cast<double>(s)));

		spare = u * mul;
		hasSpare = true;

		return v * mul;
	};

	std::vector<float> data(WATERSIM_SIZE * WATERSIM_SIZE);

	for (Texture_s& noise : m_noise)
	{
		for (float& value : data)
			value = nextGaussian();

		if (!WaterSim_CreateTexture(device, WATERSIM_SIZE, WATERSIM_SIZE, DXGI_FORMAT_R32_FLOAT,
			1, D3D11_BIND_SHADER_RESOURCE, 0, data.data(), sizeof(float), noise))
			return false;
	}

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: creates the lookup table with the twiddle factors and indices for
//          each stage of the FFT
//-----------------------------------------------------------------------------
bool CWaterSim::CreateButterflyTexture(ID3D11Device* const device)
{
	struct Texel_s
	{
		float twiddle[2];
		float index[2];
	};

	UINT bitReversed[WATERSIM_SIZE]{};
	UINT count = 1;

	for (UINT bit = 1; bit <= WATERSIM_STAGES; bit++)
	{
		for (UINT i = 0; i < count; i++)
			bitReversed[count + i] = bitReversed[i] + (WATERSIM_SIZE >> bit);

		count *= 2;
	}

	std::vector<Texel_s> data(WATERSIM_STAGES * WATERSIM_SIZE);

	for (UINT y = 0; y < WATERSIM_SIZE; y++)
	{
		for (UINT stage = 0; stage < WATERSIM_STAGES; stage++)
		{
			const UINT span = 1 << stage;
			const UINT groupSize = span * 2;

			// The angle shifts by half a turn for the bottom wings, so both
			// wings are evaluated as a + w * b.
			const UINT k = (y * (WATERSIM_SIZE / groupSize)) % WATERSIM_SIZE;
			const float angle = 6.28318531f * static_cast<float>(k) / static_cast<float>(WATERSIM_SIZE);

			const UINT top = (y % groupSize) < span ? y : y - span;
			const UINT bottom = top + span;

			Texel_s& texel = data[y * WATERSIM_STAGES + stage];

			texel.twiddle[0] = cosf(angle);
			texel.twiddle[1] = sinf(angle);
			texel.index[0] = static_cast<float>(stage == 0 ? bitReversed[top] : top);
			texel.index[1] = static_cast<float>(stage == 0 ? bitReversed[bottom] : bottom);
		}
	}

	return WaterSim_CreateTexture(device, WATERSIM_STAGES, WATERSIM_SIZE, DXGI_FORMAT_R32G32B32A32_FLOAT,
		1, D3D11_BIND_SHADER_RESOURCE, 0, data.data(), sizeof(Texel_s), m_butterfly);
}

//-----------------------------------------------------------------------------
// Purpose: creates the textures the simulation writes to
//-----------------------------------------------------------------------------
bool CWaterSim::CreateTextures(ID3D11Device* const device)
{
	const UINT bindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

	const auto create = [device, bindFlags](const DXGI_FORMAT format, Texture_s& out)
	{
		return WaterSim_CreateTexture(device, WATERSIM_SIZE, WATERSIM_SIZE, format, 1, bindFlags, 0, nullptr, 0, out);
	};

	// The normals have mips, without them the water flickers in the distance.
	// They're written before the first use, so there is no initial data.
	return create(DXGI_FORMAT_R32G32B32A32_FLOAT, m_h0k)
		&& create(DXGI_FORMAT_R32G32B32A32_FLOAT, m_h0MinusK)
		&& create(DXGI_FORMAT_R32G32_FLOAT, m_component)
		&& create(DXGI_FORMAT_R32G32_FLOAT, m_intermediate[0])
		&& create(DXGI_FORMAT_R32G32_FLOAT, m_intermediate[1])
		&& create(DXGI_FORMAT_R32G32B32A32_FLOAT, m_displacement)
		&& WaterSim_CreateTexture(device, WATERSIM_SIZE, WATERSIM_SIZE, DXGI_FORMAT_R16G16B16A16_FLOAT,
			0, bindFlags | D3D11_BIND_RENDER_TARGET, D3D11_RESOURCE_MISC_GENERATE_MIPS, nullptr, 0, m_normal);
}

//-----------------------------------------------------------------------------
// Purpose: creates the compute shaders
//-----------------------------------------------------------------------------
bool CWaterSim::CreateShaders(ID3D11Device* const device)
{
	return SUCCEEDED(device->CreateComputeShader(g_fft_spectrum_cs, sizeof(g_fft_spectrum_cs), nullptr, &m_spectrumShader))
		&& SUCCEEDED(device->CreateComputeShader(g_fft_component_cs, sizeof(g_fft_component_cs), nullptr, &m_componentShader))
		&& SUCCEEDED(device->CreateComputeShader(g_fft_butterfly_h_cs, sizeof(g_fft_butterfly_h_cs), nullptr, &m_butterflyShaderH))
		&& SUCCEEDED(device->CreateComputeShader(g_fft_butterfly_v_cs, sizeof(g_fft_butterfly_v_cs), nullptr, &m_butterflyShaderV))
		&& SUCCEEDED(device->CreateComputeShader(g_fft_heightfield_cs, sizeof(g_fft_heightfield_cs), nullptr, &m_heightfieldShader))
		&& SUCCEEDED(device->CreateComputeShader(g_fft_normal_cs, sizeof(g_fft_normal_cs), nullptr, &m_normalShader));
}

//-----------------------------------------------------------------------------
// Purpose: creates all resources
// Input  : *device -
// Output : true on success, false otherwise
//-----------------------------------------------------------------------------
bool CWaterSim::Init(ID3D11Device* const device)
{
	WaterSimStaticCB_s constants{};
	constants.windDirection[0] = sinf(WATERSIM_WIND_ANGLE);
	constants.windDirection[1] = cosf(WATERSIM_WIND_ANGLE);
	constants.windSpeed = WATERSIM_WIND_SPEED;
	constants.amplitude = WATERSIM_AMPLITUDE;
	constants.size = WATERSIM_SIZE;
	constants.patchLength = WATERSIM_PATCH_LENGTH;
	constants.pixSeparation = WATERSIM_NORMAL_WIDTH / WATERSIM_SIZE;

	const D3D11_SUBRESOURCE_DATA initialData{ &constants, 0, 0 };

	const CD3D11_BUFFER_DESC staticDesc(sizeof(WaterSimStaticCB_s), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE);
	const CD3D11_BUFFER_DESC timeDesc(sizeof(WaterSimTimeCB_s), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);

	if (SUCCEEDED(device->CreateBuffer(&staticDesc, &initialData, &m_staticCB))
		&& SUCCEEDED(device->CreateBuffer(&timeDesc, nullptr, &m_timeCB))
		&& CreateShaders(device)
		&& CreateNoiseTextures(device)
		&& CreateButterflyTexture(device)
		&& CreateTextures(device))
		return true;

	Shutdown();
	return false;
}

//-----------------------------------------------------------------------------
// Purpose: releases all resources
//-----------------------------------------------------------------------------
void CWaterSim::Shutdown()
{
	*this = CWaterSim();
}

//-----------------------------------------------------------------------------
// Purpose: advances the water to the given time
// Input  : *context -
//          curTime -
//-----------------------------------------------------------------------------
void CWaterSim::Simulate(ID3D11DeviceContext* const context, const float curTime)
{
	Assert(IsInitialized());

	D3D11_MAPPED_SUBRESOURCE mapped;

	if (FAILED(context->Map(m_timeCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return;

	WaterSimTimeCB_s* const constants = static_cast<WaterSimTimeCB_s*>(mapped.pData);

	*constants = {};
	constants->time = curTime * WATERSIM_TIME_SCALE + WATERSIM_TIME_OFFSET;

	context->Unmap(m_timeCB.Get(), 0);

	// The engine caches what it has bound, so put everything back afterwards.
	ComPtr<ID3D11ComputeShader> oldShader;
	ID3D11Buffer* oldBuffers[WATERSIM_CB_COUNT]{};
	ID3D11ShaderResourceView* oldResources[WATERSIM_SRV_COUNT]{};
	ID3D11UnorderedAccessView* oldTargets[WATERSIM_UAV_COUNT]{};

	context->CSGetShader(&oldShader, nullptr, nullptr);
	context->CSGetConstantBuffers(WATERSIM_CB_SLOT, WATERSIM_CB_COUNT, oldBuffers);
	context->CSGetShaderResources(WATERSIM_SRV_SLOT, WATERSIM_SRV_COUNT, oldResources);
	context->CSGetUnorderedAccessViews(WATERSIM_UAV_SLOT, WATERSIM_UAV_COUNT, oldTargets);

	ID3D11Buffer* const buffers[WATERSIM_CB_COUNT] = { m_staticCB.Get(), m_timeCB.Get() };
	context->CSSetConstantBuffers(WATERSIM_CB_SLOT, WATERSIM_CB_COUNT, buffers);

	const auto dispatch = [context](ID3D11ComputeShader* const shader, const UINT groupsX, const UINT groupsY,
		const std::initializer_list<const Texture_s*> inputs, const std::initializer_list<const Texture_s*> outputs)
	{
		ID3D11ShaderResourceView* resources[WATERSIM_SRV_COUNT]{};
		ID3D11UnorderedAccessView* targets[WATERSIM_UAV_COUNT]{};

		// Unbind the outputs of the last pass first, as they're inputs now.
		context->CSSetUnorderedAccessViews(WATERSIM_UAV_SLOT, WATERSIM_UAV_COUNT, targets, nullptr);

		UINT index = 0;
		for (const Texture_s* const input : inputs)
			resources[index++] = input->srv.Get();

		index = 0;
		for (const Texture_s* const output : outputs)
			targets[index++] = output->uav.Get();

		context->CSSetShaderResources(WATERSIM_SRV_SLOT, WATERSIM_SRV_COUNT, resources);
		context->CSSetUnorderedAccessViews(WATERSIM_UAV_SLOT, WATERSIM_UAV_COUNT, targets, nullptr);
		context->CSSetShader(shader, nullptr, 0);
		context->Dispatch(groupsX, groupsY, 1);
	};

	constexpr UINT numGroups = WATERSIM_SIZE / 16;

	if (!m_spectrumReady)
	{
		dispatch(m_spectrumShader.Get(), numGroups, numGroups, { &m_noise[0], &m_noise[1], &m_noise[2], &m_noise[3] }, { &m_h0k, &m_h0MinusK });
		m_spectrumReady = true;
	}

	dispatch(m_componentShader.Get(), numGroups, numGroups, { &m_h0k, &m_h0MinusK }, { &m_component });
	dispatch(m_butterflyShaderH.Get(), 1, WATERSIM_SIZE, { &m_butterfly, &m_component }, { &m_intermediate[0] });
	dispatch(m_butterflyShaderV.Get(), 1, WATERSIM_SIZE, { &m_butterfly, &m_intermediate[0] }, { &m_intermediate[1] });
	dispatch(m_heightfieldShader.Get(), numGroups, numGroups, { &m_intermediate[1] }, { &m_displacement });
	dispatch(m_normalShader.Get(), numGroups, numGroups, { &m_displacement }, { &m_normal });

	context->CSSetShader(oldShader.Get(), nullptr, 0);
	context->CSSetConstantBuffers(WATERSIM_CB_SLOT, WATERSIM_CB_COUNT, oldBuffers);
	context->CSSetUnorderedAccessViews(WATERSIM_UAV_SLOT, WATERSIM_UAV_COUNT, oldTargets, nullptr);
	context->CSSetShaderResources(WATERSIM_SRV_SLOT, WATERSIM_SRV_COUNT, oldResources);

	for (ID3D11Buffer* const buffer : oldBuffers)
		if (buffer) buffer->Release();

	for (ID3D11ShaderResourceView* const resource : oldResources)
		if (resource) resource->Release();

	for (ID3D11UnorderedAccessView* const target : oldTargets)
		if (target) target->Release();

	context->GenerateMips(m_normal.srv.Get());
}
