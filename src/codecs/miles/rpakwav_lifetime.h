#pragma once

namespace rpakwav
{
	inline bool SameLiveGeneration(const int expectedHandle, const int currentHandle,
		const bool fullyLoaded)
	{
		return fullyLoaded && expectedHandle != -1 && currentHandle == expectedHandle;
	}

	// Check the live asset owner under the pak FIFO lock. A slot address is reused.
	inline bool SameLiveProvider(const int expectedHandle, const int currentHandle,
		const void* const expectedProvider, const void* const currentProvider, const bool fullyLoaded)
	{
		return SameLiveGeneration(expectedHandle, currentHandle, fullyLoaded) &&
			expectedProvider && currentProvider == expectedProvider;
	}
}
