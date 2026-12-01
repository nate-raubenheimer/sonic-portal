// TrackParams: the parameter table, the value grid that makes state load exact, and the display text.
#include "track/TrackParams.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace sp
{
namespace
{

// Every float parameter in host order: level, pan, width, then frequency, gain and Q per band.
// Frequency and Q are log scaled, so equal knob travel is an equal ratio.
enum class Scale
{
	linear,
	log
};

struct Spec
{
	juce::String id, name, label;
	double lo, hi, initial;
	Scale scale;
	int decimals; // -1: 4 significant digits
};

// Default band centres: a low shelf, three bells and a high shelf spread across the spectrum.
constexpr std::array<double, kEqBands> defaultFreqs { 100.0, 300.0, 1000.0, 3000.0, 10000.0 };

std::array<Spec, TrackParams::numFloats> specs()
{
	std::array<Spec, TrackParams::numFloats> out;
	out[0] = { "level", "Level", "dB", LevelDb::lo, LevelDb::hi, LevelDb::neutral().value(), Scale::linear, 1 };
	out[1] = { "pan", "Pan", "", Pan::lo, Pan::hi, Pan::neutral().value(), Scale::linear, 0 };
	out[2] = { "width", "Width", "dB", SideDb::lo, SideDb::hi, SideDb::neutral().value(), Scale::linear, 1 };
	for (int b = 0; b < kEqBands; ++b)
	{
		const auto id = "band" + juce::String (b + 1) + "_";
		const auto name = "Band " + juce::String (b + 1) + " ";
		auto* band = &out[static_cast<std::size_t> (3 + 3 * b)];
		band[0] = { id + "freq", name + "Freq", "Hz", EqFreq::lo, EqFreq::hi, defaultFreqs[static_cast<std::size_t> (b)], Scale::log, -1 };
		band[1] = { id + "gain", name + "Gain", "dB", EqGain::lo, EqGain::hi, EqGain::neutral().value(), Scale::linear, 1 };
		band[2] = { id + "q", name + "Q", "", EqQ::lo, EqQ::hi, EqQ::neutral().value(), Scale::log, 2 };
	}
	return out;
}

// Every value sits on a grid, so convertFrom0to1 (convertTo0to1 (v)) returns v bit for bit. That keeps
// a default exactly neutral after a host resets it, and lets state load restore every value. Linear
// parameters step by 0.01 (dB or pan). Log parameters keep 4 significant digits, a step of 0.1% or
// less. The grid is computed in double, so each point is the float nearest its decimal value. Both
// clamp first, which also covers typed text and a loaded state that is out of range.
float snapLinear (float start, float end, float value)
{
	value = std::clamp (value, start, end);
	const auto hundredths = std::round (double (start) * 100) + std::round ((double (value) - start) * 100);
	return static_cast<float> (hundredths / 100);
}

float snapSignificant (float start, float end, float value)
{
	value = std::clamp (value, start, end);
	const auto scale = std::pow (10.0, 3.0 - std::floor (std::log10 (double (value))));
	return static_cast<float> (std::round (double (value) * scale) / scale);
}

juce::NormalisableRange<float> rangeOf (const Spec& spec)
{
	const auto lo = static_cast<float> (spec.lo), hi = static_cast<float> (spec.hi);
	if (spec.scale == Scale::linear)
		return { lo, hi, [] (float start, float end, float normalised) { return start + (end - start) * normalised; },
				 [] (float start, float end, float value) { return (value - start) / (end - start); }, snapLinear };
	return { lo, hi, [] (float start, float end, float normalised) { return start * std::pow (end / start, normalised); },
			 [] (float start, float end, float value) { return std::log (value / start) / std::log (end / start); }, snapSignificant };
}

// Rounds before formatting, so a value that rounds to zero never reads "-0.0". Frequencies show
// their 4 significant digits without trailing zeros: 20.45, 440, 1000, 12500.
juce::String number (float v, int decimals)
{
	if (decimals < 0)
	{
		const auto text = juce::String (v, std::max (0, 3 - static_cast<int> (std::floor (std::log10 (v)))));
		return text.containsChar ('.') ? text.trimCharactersAtEnd ("0").trimCharactersAtEnd (".") : text;
	}
	const auto scale = std::pow (10.0f, static_cast<float> (decimals));
	return juce::String (std::round (v * scale) / scale + 0.0f, decimals);
}

// Pan reads as a mixing desk does: L100 to C to R100.
juce::String panText (float pan, int)
{
	const auto percent = juce::roundToInt (std::abs (pan) * 100.0f);
	return percent == 0 ? juce::String ("C") : (pan < 0 ? "L" : "R") + juce::String (percent);
}

float panFromText (const juce::String& text)
{
	const auto t = text.trim().toUpperCase();
	const auto percent = t.retainCharacters ("0123456789.").getFloatValue();
	if (t.startsWith ("L"))
		return -percent / 100.0f;
	if (t.startsWith ("R"))
		return percent / 100.0f;
	if (t.startsWith ("C"))
		return 0.0f;
	return t.getFloatValue() / 100.0f;
}

std::unique_ptr<juce::AudioParameterFloat> makeFloat (const Spec& spec)
{
	auto attributes = juce::AudioParameterFloatAttributes().withLabel (spec.label);
	if (spec.id == "pan")
		attributes = attributes.withStringFromValueFunction (panText).withValueFromStringFunction (panFromText);
	else
		attributes = attributes.withStringFromValueFunction ([decimals = spec.decimals] (float v, int) { return number (v, decimals); });
	const auto range = rangeOf (spec);
	const auto initial = range.snapToLegalValue (static_cast<float> (spec.initial));
	// Version hint 1: the release each parameter first appeared in. JUCE's AU wrapper uses it to keep
	// the parameter order stable in Logic and GarageBand, so a parameter added later takes a higher hint.
	return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { spec.id, 1 }, spec.name, range, initial, attributes);
}

// The root type of SP Track's state tree. Saved projects carry it, so it is permanent. load and
// TrackProcessor::setStateInformation use it to tell SP Track's state from anything else.
const juce::Identifier stateType { "SPTrack" };

} // namespace

TrackParams::TrackParams (juce::AudioProcessor& processor)
{
	const auto table = specs();
	for (std::size_t i = 0; i < table.size(); ++i)
	{
		auto param = makeFloat (table[i]);
		floats[i] = param.get();
		processor.addParameter (param.release());
	}
	auto bypass = std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false);
	bypassParam = bypass.get();
	processor.addParameter (bypass.release());
}

UserParams TrackParams::read() const noexcept
{
	UserParams user;
	user.level = LevelDb::clamp (floats[0]->get());
	user.pan = Pan::clamp (floats[1]->get());
	user.width = SideDb::clamp (floats[2]->get());
	for (std::size_t b = 0; b < user.eq.size(); ++b)
	{
		const auto* band = &floats[3 + 3 * b];
		user.eq[b] = { EqFreq::clamp (band[0]->get()), EqGain::clamp (band[1]->get()), EqQ::clamp (band[2]->get()) };
	}
	user.bypass = bypassParam->get();
	return user;
}

juce::ValueTree TrackParams::save() const
{
	juce::ValueTree state (stateType);
	for (const auto* param : floats)
		state.setProperty (param->getParameterID(), param->get(), nullptr);
	state.setProperty (bypassParam->getParameterID(), bypassParam->get(), nullptr);
	return state;
}

void TrackParams::load (const juce::ValueTree& state)
{
	if (! state.hasType (stateType))
		return;
	auto restore = [&state] (juce::RangedAudioParameter& param)
	{
		const auto* value = state.getPropertyPointer (param.getParameterID());
		if (value != nullptr && std::isfinite (static_cast<float> (*value)))
			param.setValueNotifyingHost (param.convertTo0to1 (static_cast<float> (*value)));
	};
	for (auto* param : floats)
		restore (*param);
	restore (*bypassParam);
}

rt::RtParams toRtParams (const UserParams& user, std::uint32_t rampSamples) noexcept
{
	rt::RtParams p;
	p.ramp_samples = rampSamples;
	for (std::size_t b = 0; b < user.eq.size(); ++b)
		p.eq[b] = { static_cast<float> (user.eq[b].freq.value()), static_cast<float> (user.eq[b].gain.value()),
					static_cast<float> (user.eq[b].q.value()) };
	if (user.bypass)
	{
		for (auto& band : p.eq)
			band.gain_db = 0.0f;
		return p;
	}
	p.level_gain = static_cast<float> (std::pow (10.0, user.level.value() / 20.0));
	p.pan = static_cast<float> (user.pan.value());
	p.side_gain = static_cast<float> (std::pow (10.0, user.width.value() / 20.0));
	return p;
}

} // namespace sp
