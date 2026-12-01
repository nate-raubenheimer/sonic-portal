// SP Track's host parameters and what processBlock does with them. The parameter table is the
// review-gated contract (IDs, names, ranges, defaults, order), so any change to it fails here first.
// Builds into test-juce-track. Run it with `ctest --test-dir build -R juce.track`.
#include "track/TrackParams.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <vector>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace
{

using Catch::Approx;

struct Row
{
	const char* id;
	const char* name;
	const char* label;
	float lo, hi, initial;
	const char* initialText;
};

// The reviewed table, in host order.
const std::vector<Row> table {
	{ "level", "Level", "dB", -60, 12, 0, "0.0" },
	{ "pan", "Pan", "", -1, 1, 0, "C" },
	{ "width", "Width", "dB", -24, 6, 0, "0.0" },
	{ "band1_freq", "Band 1 Freq", "Hz", 20, 20000, 100, "100" },
	{ "band1_gain", "Band 1 Gain", "dB", -15, 15, 0, "0.0" },
	{ "band1_q", "Band 1 Q", "", 0.2f, 10, 0.71f, "0.71" },
	{ "band2_freq", "Band 2 Freq", "Hz", 20, 20000, 300, "300" },
	{ "band2_gain", "Band 2 Gain", "dB", -15, 15, 0, "0.0" },
	{ "band2_q", "Band 2 Q", "", 0.2f, 10, 0.71f, "0.71" },
	{ "band3_freq", "Band 3 Freq", "Hz", 20, 20000, 1000, "1000" },
	{ "band3_gain", "Band 3 Gain", "dB", -15, 15, 0, "0.0" },
	{ "band3_q", "Band 3 Q", "", 0.2f, 10, 0.71f, "0.71" },
	{ "band4_freq", "Band 4 Freq", "Hz", 20, 20000, 3000, "3000" },
	{ "band4_gain", "Band 4 Gain", "dB", -15, 15, 0, "0.0" },
	{ "band4_q", "Band 4 Q", "", 0.2f, 10, 0.71f, "0.71" },
	{ "band5_freq", "Band 5 Freq", "Hz", 20, 20000, 10000, "10000" },
	{ "band5_gain", "Band 5 Gain", "dB", -15, 15, 0, "0.0" },
	{ "band5_q", "Band 5 Q", "", 0.2f, 10, 0.71f, "0.71" },
	{ "bypass", "Bypass", "", 0, 1, 0, "Off" },
};

// A bare processor to hold a TrackParams, the way TrackProcessor does.
struct Holder final : juce::AudioProcessor
{
	sp::TrackParams params { *this };

	const juce::String getName() const override { return "holder"; }
	void prepareToPlay (double, int) override {}
	void releaseResources() override {}
	void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
	double getTailLengthSeconds() const override { return 0; }
	bool acceptsMidi() const override { return false; }
	bool producesMidi() const override { return false; }
	juce::AudioProcessorEditor* createEditor() override { return nullptr; }
	bool hasEditor() const override { return false; }
	int getNumPrograms() override { return 1; }
	int getCurrentProgram() override { return 0; }
	void setCurrentProgram (int) override {}
	const juce::String getProgramName (int) override { return {}; }
	void changeProgramName (int, const juce::String&) override {}
	void getStateInformation (juce::MemoryBlock&) override {}
	void setStateInformation (const void*, int) override {}
};

juce::RangedAudioParameter& param (juce::AudioProcessor& p, const juce::String& id)
{
	for (auto* candidate : p.getParameters())
		if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (candidate); ranged && ranged->getParameterID() == id)
			return *ranged;
	FAIL ("no parameter " << id);
	throw;
}

void setPlain (juce::AudioProcessor& p, const juce::String& id, float plain)
{
	auto& prm = param (p, id);
	prm.setValueNotifyingHost (prm.convertTo0to1 (plain));
}

enum class Bus
{
	stereo,
	monoToStereo,
	mono
};

std::unique_ptr<juce::AudioProcessor> makeTrack (Bus bus = Bus::stereo, double rate = 48000, int block = 64)
{
	std::unique_ptr<juce::AudioProcessor> p (createPluginFilter());
	if (bus != Bus::stereo)
	{
		juce::AudioProcessor::BusesLayout layout;
		layout.inputBuses.add (juce::AudioChannelSet::mono());
		layout.outputBuses.add (bus == Bus::mono ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
		REQUIRE (p->setBusesLayout (layout));
	}
	p->setRateAndBufferSizeDetails (rate, block);
	p->prepareToPlay (rate, block);
	return p;
}

// Runs constant input through the processor for `frames` samples in 64-sample blocks and returns
// the last output frame.
std::pair<float, float> settle (juce::AudioProcessor& p, float left, float right, int frames = 4800)
{
	juce::AudioBuffer<float> buffer (std::max (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels()), 64);
	juce::MidiBuffer midi;
	for (int done = 0; done < frames; done += 64)
	{
		for (int i = 0; i < 64; ++i)
		{
			buffer.setSample (0, i, left);
			if (buffer.getNumChannels() > 1)
				buffer.setSample (1, i, right);
		}
		p.processBlock (buffer, midi);
	}
	return { buffer.getSample (0, 63), buffer.getSample (buffer.getNumChannels() - 1, 63) };
}

double db (double gain) { return 20 * std::log10 (gain); }

} // namespace

TEST_CASE ("SP Track exposes the reviewed parameter table, in order")
{
	auto track = makeTrack();
	const auto& params = track->getParameters();
	REQUIRE (static_cast<std::size_t> (params.size()) == table.size());
	for (std::size_t i = 0; i < table.size(); ++i)
	{
		const auto& row = table[i];
		INFO ("row " << i << " " << row.id);
		auto* p = dynamic_cast<juce::RangedAudioParameter*> (params[static_cast<int> (i)]);
		REQUIRE (p != nullptr);
		CHECK (p->getParameterID() == row.id);
		CHECK (p->getName (100) == row.name);
		CHECK (p->getLabel() == row.label);
		CHECK (p->getNormalisableRange().start == row.lo);
		CHECK (p->getNormalisableRange().end == row.hi);
		CHECK (p->convertFrom0to1 (p->getDefaultValue()) == Approx (row.initial).margin (1e-4));
		CHECK (p->getText (p->getDefaultValue(), 100) == row.initialText);
		CHECK (p->isAutomatable());
	}
	REQUIRE (track->getBypassParameter() == &param (*track, "bypass"));
}

TEST_CASE ("Values read as a mixing desk shows them")
{
	auto track = makeTrack();
	auto& pan = param (*track, "pan");
	CHECK (pan.getText (pan.convertTo0to1 (-1), 100) == "L100");
	CHECK (pan.getText (pan.convertTo0to1 (0.5f), 100) == "R50");
	CHECK (pan.getValueForText ("L25") == Approx (pan.convertTo0to1 (-0.25f)));
	CHECK (pan.getValueForText ("C") == Approx (0.5));
	CHECK (pan.getValueForText ("R100") == Approx (1.0));

	auto& freq = param (*track, "band1_freq");
	CHECK (freq.getText (freq.convertTo0to1 (20.45f), 100) == "20.45");
	CHECK (freq.getText (freq.convertTo0to1 (440), 100) == "440");
	CHECK (freq.getText (freq.convertTo0to1 (12500), 100) == "12500");
	auto& level = param (*track, "level");
	CHECK (level.getText (level.convertTo0to1 (-0.01f), 100) == "0.0");
	CHECK (level.getText (level.convertTo0to1 (-0.06f), 100) == "-0.1");
	CHECK (level.getText (level.convertTo0to1 (6), 100) == "6.0");
}

TEST_CASE ("Every host range maps to RtParams and back")
{
	Holder holder;
	// For each float parameter: the RtParams field it drives, as a function of its plain value.
	struct Mapping
	{
		const char* id;
		float (*field) (const sp::rt::RtParams&);
		double (*expected) (double plain);
	};
	auto dbToGain = [] (double v) { return std::pow (10.0, v / 20.0); };
	auto same = [] (double v) { return v; };
	std::vector<Mapping> mappings {
		{ "level", [] (const sp::rt::RtParams& r) { return r.level_gain; }, dbToGain },
		{ "pan", [] (const sp::rt::RtParams& r) { return r.pan; }, same },
		{ "width", [] (const sp::rt::RtParams& r) { return r.side_gain; }, dbToGain },
	};
	static constexpr const char* bandIds[5][3] = {
		{ "band1_freq", "band1_gain", "band1_q" }, { "band2_freq", "band2_gain", "band2_q" }, { "band3_freq", "band3_gain", "band3_q" },
		{ "band4_freq", "band4_gain", "band4_q" }, { "band5_freq", "band5_gain", "band5_q" },
	};
	// Captureless lambdas cannot close over the band, so each band gets its own three.
	auto addBand = [&] (auto bandIndex)
	{
		constexpr int b = decltype (bandIndex)::value;
		mappings.push_back ({ bandIds[b][0], [] (const sp::rt::RtParams& r) { return r.eq[b].freq_hz; }, same });
		mappings.push_back ({ bandIds[b][1], [] (const sp::rt::RtParams& r) { return r.eq[b].gain_db; }, same });
		mappings.push_back ({ bandIds[b][2], [] (const sp::rt::RtParams& r) { return r.eq[b].q; }, same });
	};
	addBand (std::integral_constant<int, 0> {});
	addBand (std::integral_constant<int, 1> {});
	addBand (std::integral_constant<int, 2> {});
	addBand (std::integral_constant<int, 3> {});
	addBand (std::integral_constant<int, 4> {});
	REQUIRE (mappings.size() == static_cast<std::size_t> (sp::TrackParams::numFloats));

	for (const auto& m : mappings)
	{
		auto& p = param (holder, m.id);
		for (const float normalised : { 0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.0f })
		{
			INFO (m.id << " at " << normalised);
			p.setValueNotifyingHost (normalised);
			const float plain = p.convertFrom0to1 (normalised);
			CHECK (p.convertTo0to1 (plain) == Approx (normalised).margin (1e-4));
			CHECK (p.convertFrom0to1 (p.convertTo0to1 (plain)) == plain);
			const auto rt = sp::toRtParams (holder.params.read(), 960);
			CHECK (m.field (rt) == Approx (m.expected (plain)).epsilon (1e-6));
			CHECK (rt.ramp_samples == 960);
		}
		p.setValueNotifyingHost (p.getDefaultValue());
	}
	// The ends of the log ranges land on the units.h bounds.
	CHECK (param (holder, "band1_freq").convertFrom0to1 (1.0f) == Approx (20000));
	CHECK (param (holder, "band1_q").convertFrom0to1 (0.0f) == Approx (0.2));
}

TEST_CASE ("Bypass is neutral and keeps EQ frequencies and Qs")
{
	Holder holder;
	setPlain (holder, "level", 6);
	setPlain (holder, "pan", -0.5f);
	setPlain (holder, "width", -6);
	setPlain (holder, "band2_freq", 440);
	setPlain (holder, "band2_gain", 9);
	setPlain (holder, "band2_q", 3);
	param (holder, "bypass").setValueNotifyingHost (1);
	const auto rt = sp::toRtParams (holder.params.read(), 960);
	CHECK (rt.level_gain == 1.0f);
	CHECK (rt.pan == 0.0f);
	CHECK (rt.side_gain == 1.0f);
	CHECK (rt.eq[1].gain_db == 0.0f);
	CHECK (rt.eq[1].freq_hz == Approx (440).epsilon (1e-5));
	CHECK (rt.eq[1].q == Approx (3).epsilon (1e-5));
}

TEST_CASE ("State save then load restores every value exactly")
{
	std::mt19937 rng (7);
	std::uniform_real_distribution<float> u (0.0f, 1.0f);
	auto source = makeTrack();
	for (auto* p : source->getParameters())
		p->setValueNotifyingHost (u (rng));
	juce::MemoryBlock saved;
	source->getStateInformation (saved);

	auto loaded = makeTrack();
	loaded->setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
	const auto& a = source->getParameters();
	const auto& b = loaded->getParameters();
	REQUIRE (a.size() == b.size());
	for (int i = 0; i < a.size(); ++i)
	{
		INFO (dynamic_cast<juce::RangedAudioParameter*> (a[i])->getParameterID());
		if (auto* fa = dynamic_cast<juce::AudioParameterFloat*> (a[i]))
		{
			const float pa = fa->get(), pb = dynamic_cast<juce::AudioParameterFloat*> (b[i])->get();
			const float na = a[i]->getValue(), nb = b[i]->getValue();
			CHECK (std::memcmp (&pa, &pb, sizeof pa) == 0);
			CHECK (std::memcmp (&na, &nb, sizeof na) == 0);
		}
		else
		{
			CHECK (dynamic_cast<juce::AudioParameterBool*> (a[i])->get() == dynamic_cast<juce::AudioParameterBool*> (b[i])->get());
		}
	}

	// Out of range values load clamped, and a non-number is skipped.
	juce::ValueTree odd ("SPTrack");
	odd.setProperty ("band1_freq", -5.0, nullptr);
	odd.setProperty ("level", 99.0, nullptr);
	odd.setProperty ("pan", std::numeric_limits<double>::quiet_NaN(), nullptr);
	juce::MemoryBlock oddState;
	{
		juce::MemoryOutputStream stream (oddState, false);
		odd.writeToStream (stream);
	}
	loaded->setStateInformation (oddState.getData(), static_cast<int> (oddState.getSize()));
	CHECK (dynamic_cast<juce::AudioParameterFloat&> (param (*loaded, "band1_freq")).get() == 20.0f);
	CHECK (dynamic_cast<juce::AudioParameterFloat&> (param (*loaded, "level")).get() == 12.0f);
	CHECK (param (*loaded, "pan").getValue() == param (*source, "pan").getValue());

	// A state from another plug-in, or garbage, changes nothing.
	auto untouched = makeTrack();
	const char junk[] = "not a state";
	untouched->setStateInformation (junk, sizeof junk);
	CHECK (param (*untouched, "level").getValue() == param (*untouched, "level").getDefaultValue());
}

TEST_CASE ("Defaults pass audio through bit for bit")
{
	auto track = makeTrack();
	std::mt19937 rng (3);
	std::uniform_real_distribution<float> u (-1.0f, 1.0f);
	juce::AudioBuffer<float> buffer (2, 64), input (2, 64);
	juce::MidiBuffer midi;
	for (int block = 0; block < 100; ++block)
	{
		for (int ch = 0; ch < 2; ++ch)
			for (int i = 0; i < 64; ++i)
				input.setSample (ch, i, u (rng));
		buffer.makeCopyOf (input);
		track->processBlock (buffer, midi);
		for (int ch = 0; ch < 2; ++ch)
			REQUIRE (std::memcmp (buffer.getReadPointer (ch), input.getReadPointer (ch), 64 * sizeof (float)) == 0);
	}
}

TEST_CASE ("processBlock applies level, pan and width from the host parameters")
{
	SECTION ("level +6 dB")
	{
		auto track = makeTrack();
		setPlain (*track, "level", 6);
		const auto [l, r] = settle (*track, 0.25f, -0.25f);
		CHECK (db (l / 0.25) == Approx (6).margin (1e-4));
		CHECK (db (-r / 0.25) == Approx (6).margin (1e-4));
	}
	SECTION ("stereo pan is balance: R50 attenuates only the left, by cos(pi/4)")
	{
		auto track = makeTrack();
		setPlain (*track, "pan", 0.5f);
		const auto [l, r] = settle (*track, 0.5f, 0.5f);
		CHECK (l == Approx (0.5 * std::cos (std::numbers::pi / 4)).epsilon (1e-5));
		CHECK (r == Approx (0.5).epsilon (1e-6));
	}
	SECTION ("width +6 dB doubles the side")
	{
		auto track = makeTrack();
		setPlain (*track, "width", 6);
		const auto [l, r] = settle (*track, 0.5f, 0.1f); // mid 0.3, side 0.2
		const double side = std::pow (10.0, 6.0 / 20.0) * 0.2;
		CHECK (l == Approx (0.3 + side).epsilon (1e-5));
		CHECK (r == Approx (0.3 - side).epsilon (1e-5));
	}
	SECTION ("bypass passes audio through whatever the other parameters say")
	{
		auto track = makeTrack();
		setPlain (*track, "level", 6);
		setPlain (*track, "band3_gain", 12);
		param (*track, "bypass").setValueNotifyingHost (1);
		const auto [l, r] = settle (*track, 0.5f, -0.25f);
		CHECK (l == 0.5f);
		CHECK (r == -0.25f);
	}
}

TEST_CASE ("SP Track accepts stereo, mono to stereo and mono buses")
{
	auto track = makeTrack();
	const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
	auto layout = [] (juce::AudioChannelSet in, juce::AudioChannelSet out)
	{
		juce::AudioProcessor::BusesLayout l;
		l.inputBuses.add (in);
		l.outputBuses.add (out);
		return l;
	};
	CHECK (track->checkBusesLayoutSupported (layout (stereo, stereo)));
	CHECK (track->checkBusesLayoutSupported (layout (mono, stereo)));
	CHECK (track->checkBusesLayoutSupported (layout (mono, mono)));
	CHECK_FALSE (track->checkBusesLayoutSupported (layout (stereo, mono)));
	CHECK_FALSE (track->checkBusesLayoutSupported (layout (juce::AudioChannelSet::create5point1(), juce::AudioChannelSet::create5point1())));
}

TEST_CASE ("A mono output ignores pan and applies level, even on a block longer than promised")
{
	auto track = makeTrack (Bus::mono, 48000, 64);
	setPlain (*track, "pan", 1);
	setPlain (*track, "level", 6);
	settle (*track, 0.5f, 0, 4800);
	juce::AudioBuffer<float> buffer (1, 200);
	juce::MidiBuffer midi;
	for (int i = 0; i < 200; ++i)
		buffer.setSample (0, i, 0.5f);
	track->processBlock (buffer, midi);
	for (int i = 0; i < 200; ++i)
		REQUIRE (db (buffer.getSample (0, i) / 0.5) == Approx (6).margin (1e-4));
}

TEST_CASE ("A mono input pans with constant power, unity on each side at centre")
{
	auto track = makeTrack (Bus::monoToStereo);
	REQUIRE (track->getMainBusNumInputChannels() == 1);
	// The right channel's input is ignored on a mono bus, whatever it holds.
	auto [l, r] = settle (*track, 0.5f, 123.0f);
	CHECK (l == Approx (0.5).epsilon (1e-6));
	CHECK (r == Approx (0.5).epsilon (1e-6));

	setPlain (*track, "pan", 0.5f);
	std::tie (l, r) = settle (*track, 0.5f, 123.0f);
	CHECK (l == Approx (0.5 * std::sqrt (2.0) * std::sin (std::numbers::pi / 8)).epsilon (1e-5));
	CHECK (r == Approx (0.5 * std::sqrt (2.0) * std::sin (3 * std::numbers::pi / 8)).epsilon (1e-5));
}

TEST_CASE ("A level change ramps linearly over 20 ms")
{
	for (const double rate : { 44100.0, 48000.0, 96000.0 })
	{
		INFO ("rate " << rate);
		auto track = makeTrack (Bus::stereo, rate, 64);
		const auto ramp = static_cast<int> (std::lround (0.020 * rate));
		settle (*track, 1.0f, 1.0f, 640);
		setPlain (*track, "level", -12);
		const double target = std::pow (10.0, param (*track, "level").convertFrom0to1 (param (*track, "level").getValue()) / 20.0);

		std::vector<float> out;
		juce::AudioBuffer<float> buffer (2, 64);
		juce::MidiBuffer midi;
		while (static_cast<int> (out.size()) < ramp + 128)
		{
			for (int i = 0; i < 64; ++i)
				buffer.setSample (0, i, 1.0f), buffer.setSample (1, i, 1.0f);
			track->processBlock (buffer, midi);
			out.insert (out.end(), buffer.getReadPointer (0), buffer.getReadPointer (0) + 64);
		}
		const double step = (target - 1.0) / ramp;
		CHECK (out[0] == Approx (1.0 + step).epsilon (1e-5));
		CHECK (out[static_cast<std::size_t> (ramp / 2 - 1)] == Approx (1.0 + step * (ramp / 2)).epsilon (1e-5));
		CHECK (out[static_cast<std::size_t> (ramp - 2)] != Approx (target).epsilon (1e-7));
		CHECK (out[static_cast<std::size_t> (ramp - 1)] == Approx (target).epsilon (1e-6));
		CHECK (out.back() == Approx (target).epsilon (1e-6));
	}
}
