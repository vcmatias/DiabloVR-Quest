#pragma once
#ifndef NOSOUND

#include <algorithm>
#include <memory>

#include <Aulib/Stream.h>

#ifdef DEVILUTIONX_RESAMPLER_SPEEX
#include <Aulib/ResamplerSpeex.h>
#endif

#ifdef DVL_AULIB_SUPPORTS_SDL_RESAMPLER
#include <Aulib/ResamplerSdl.h>
#endif

#include "options.h"

namespace devilution {

inline std::unique_ptr<Aulib::Resampler> CreateAulibResampler(int sourceRate)
{
	if (Aulib::sampleRate() == sourceRate)
		return nullptr;
	switch (*sgOptions.Audio.resampler) {
#ifdef DEVILUTIONX_RESAMPLER_SPEEX
	case Resampler::Speex:
#ifdef DEVILUTIONX_QUEST_VR
		// Every sound is converted to the headset's 48 kHz here: keep the treble.
		return std::make_unique<Aulib::ResamplerSpeex>(std::max<int>(*sgOptions.Audio.resamplingQuality, 6));
#else
		return std::make_unique<Aulib::ResamplerSpeex>(*sgOptions.Audio.resamplingQuality);
#endif
#endif
#ifdef DVL_AULIB_SUPPORTS_SDL_RESAMPLER
	case Resampler::SDL:
		return std::make_unique<Aulib::ResamplerSdl>();
#endif
	}
	return nullptr;
}

} // namespace devilution

#endif // !NOSOUND
