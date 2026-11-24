#pragma once

// SP_NONBLOCKING marks a function that runs on the audio thread. Put it on the definition:
//
//     void TrackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) SP_NONBLOCKING
//
// Under RealtimeSanitizer (-fsanitize=realtime) it expands to [[clang::nonblocking]], and RTSan aborts
// on any allocation, lock or blocking system call made while the function runs. Every other build
// expands it to nothing, so it never changes the code a host runs.
#if defined(__has_feature)
	#if __has_feature(realtime_sanitizer)
		#define SP_NONBLOCKING [[clang::nonblocking]]
	#endif
#endif
#ifndef SP_NONBLOCKING
	#define SP_NONBLOCKING
#endif
