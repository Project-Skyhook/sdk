//=============================================================================//
//
// Purpose: FFT water simulation, runs entirely on the GPU
//
//=============================================================================//
#ifndef WATERSIM_H
#define WATERSIM_H
#ifndef DEDICATED
#include <d3d11.h>
#include <wrl/client.h>

// Keep in sync with 'shaders/water/fft_butterfly.hlsli'.
#define WATERSIM_SIZE 256
#define WATERSIM_STAGES 8

static_assert((1 << WATERSIM_STAGES) == WATERSIM_SIZE, "Water simulation needs to be run on a power of 2 dimension");

//-----------------------------------------------------------------------------
// All methods have to be called from the render thread.
//-----------------------------------------------------------------------------
class CWaterSim
{
public:
	bool Init(ID3D11Device* const device);
	void Shutdown();

	void Simulate(ID3D11DeviceContext* const context, const float curTime);

	inline bool IsInitialized() const { return m_normal.srv != nullptr; }
	inline bool HasSimulated() const { return m_spectrumReady; }

	// Wave height, repeats.
	inline ID3D11ShaderResourceView* GetDisplacement() const { return m_displacement.srv.Get(); }
	// Surface normal with mips, repeats.
	inline ID3D11ShaderResourceView* GetNormal() const { return m_normal.srv.Get(); }

private:
	struct Texture_s
	{
		Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
	};

	bool CreateTextures(ID3D11Device* const device);
	bool CreateNoiseTextures(ID3D11Device* const device);
	bool CreateButterflyTexture(ID3D11Device* const device);
	bool CreateShaders(ID3D11Device* const device);

	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_spectrumShader;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_componentShader;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_butterflyShaderH;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_butterflyShaderV;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_heightfieldShader;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_normalShader;

	Microsoft::WRL::ComPtr<ID3D11Buffer> m_staticCB;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_timeCB;

	Texture_s m_noise[4];
	Texture_s m_butterfly;
	Texture_s m_h0k;
	Texture_s m_h0MinusK;
	Texture_s m_component;
	Texture_s m_intermediate[2];
	Texture_s m_displacement;
	Texture_s m_normal;

	bool m_spectrumReady = false;
};

#endif // DEDICATED
#endif // WATERSIM_H
