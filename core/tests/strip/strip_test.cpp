// StripProcessor against analytic references: the RBJ cookbook magnitude formula, the spike #5
// width and balance formulas, both pan laws, exact ramp lengths, and a per-sample EQ ramp.
// Verifies P06, issue #16.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <random>
#include <vector>
#include "sp/strip.h"

namespace {

using sp::rt::RtParams;

struct Stereo {
	std::vector<float> l, r;
	explicit Stereo(std::size_t n) : l(n), r(n) {}
};

Stereo noise(std::size_t n, unsigned seed, double side_amount) {
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> u(-0.5f, 0.5f);
	Stereo s(n);
	for (std::size_t i = 0; i < n; ++i) {
		const float common = u(rng), diff = u(rng);
		s.l[i] = common + float(side_amount) * diff;
		s.r[i] = common - float(side_amount) * 0.5f * diff;
	}
	return s;
}

void run(sp::StripProcessor& strip, const RtParams& p, Stereo& s, std::size_t block) {
	for (std::size_t i = 0; i < s.l.size(); i += block) {
		const auto n = std::uint32_t(std::min(block, s.l.size() - i));
		strip.process(p, s.l.data() + i, s.r.data() + i, n);
	}
}

double energy(const std::vector<float>& x) {
	double e = 0;
	for (float v : x) e += double(v) * v;
	return e;
}

// Spike #5: 10 log10(sum S^2 / sum M^2), M = (L+R)/2, S = (L-R)/2.
double stereo_width_db(const Stereo& s) {
	double m2 = 0, s2 = 0;
	for (std::size_t i = 0; i < s.l.size(); ++i) {
		const double m = (double(s.l[i]) + s.r[i]) / 2, d = (double(s.l[i]) - s.r[i]) / 2;
		m2 += m * m;
		s2 += d * d;
	}
	return 10 * std::log10(s2 / m2);
}

// RBJ Audio EQ Cookbook: coefficients, then its closed-form magnitude with phi = sin^2(w/2).
struct Rbj { double b0, b1, b2, a0, a1, a2; };

Rbj rbj(sp::EqBandKind kind, double fs, double f0, double gain_db, double q) {
	const double A = std::pow(10, gain_db / 40), w0 = 2 * std::numbers::pi * f0 / fs;
	const double c = std::cos(w0), alpha = std::sin(w0) / (2 * q), sa = 2 * std::sqrt(A) * alpha;
	switch (kind) {
	case sp::EqBandKind::Bell:
		return {1 + alpha * A, -2 * c, 1 - alpha * A, 1 + alpha / A, -2 * c, 1 - alpha / A};
	case sp::EqBandKind::LowShelf:
		return {A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa),
		        (A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa};
	case sp::EqBandKind::HighShelf:
		return {A * ((A + 1) + (A - 1) * c + sa), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sa),
		        (A + 1) - (A - 1) * c + sa, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sa};
	}
	return {};
}

double rbj_magnitude_db(const Rbj& k, double fs, double f) {
	const double phi = std::pow(std::sin(std::numbers::pi * f / fs), 2);
	auto poly = [phi](double x0, double x1, double x2) {
		return std::pow(x0 + x1 + x2, 2) - 4 * (x0 * x1 + 4 * x0 * x2 + x1 * x2) * phi + 16 * x0 * x2 * phi * phi;
	};
	return 10 * std::log10(poly(k.b0, k.b1, k.b2) / poly(k.a0, k.a1, k.a2));
}

// Magnitude of the strip itself at f, from its impulse response.
double measured_magnitude_db(const std::vector<float>& h, double fs, double f) {
	std::complex<double> sum = 0;
	const double w = 2 * std::numbers::pi * f / fs;
	for (std::size_t n = 0; n < h.size(); ++n) sum += double(h[n]) * std::polar(1.0, -w * double(n));
	return 20 * std::log10(std::abs(sum));
}

std::vector<double> log_spaced(double lo, double hi, int count) {
	std::vector<double> out;
	for (int i = 0; i < count; ++i) out.push_back(lo * std::pow(hi / lo, double(i) / (count - 1)));
	return out;
}

} // namespace

TEST_CASE("each band type matches the RBJ cookbook magnitude within 0.01 dB at 30 frequencies") {
	struct Case { int band; double fs, freq, gain_db, q; };
	const Case cases[] = {
	    {0, 48000, 120, 6, 0.71},    // low shelf
	    {0, 44100, 20, 15, 0.71},    // low shelf at the bottom of its range
	    {2, 48000, 1000, -9, 2},     // bell
	    {1, 48000, 250, 12, 8},      // narrow bell
	    {3, 44100, 18000, -15, 0.3}, // wide bell near Nyquist
	    {4, 48000, 8000, -6, 0.71},  // high shelf
	    {4, 44100, 3000, 10, 2},     // resonant high shelf
	};
	for (const auto& c : cases) {
		const auto kind = sp::kEqBandKinds[std::size_t(c.band)];
		CAPTURE(c.band, c.fs, c.freq, c.gain_db, c.q);
		RtParams p;
		p.eq[std::size_t(c.band)] = {float(c.freq), float(c.gain_db), float(c.q)};
		sp::StripProcessor strip;
		strip.prepare(c.fs);
		strip.reset(p);
		Stereo h(1 << 16);
		h.l[0] = h.r[0] = 1.0f;
		run(strip, p, h, 512);

		// The reference uses the parameters as the strip receives them, rounded to float.
		const Rbj ref = rbj(kind, c.fs, double(float(c.freq)), double(float(c.gain_db)), double(float(c.q)));
		for (double f : log_spaced(20, std::min(20000.0, 0.49 * c.fs), 30)) {
			CAPTURE(f);
			CHECK(std::abs(measured_magnitude_db(h.l, c.fs, f) - rbj_magnitude_db(ref, c.fs, f)) <= 0.01);
		}
		// Anchor the reference itself: a bell peaks at its gain, a shelf reaches it at its far end.
		if (kind == sp::EqBandKind::Bell) CHECK(std::abs(rbj_magnitude_db(ref, c.fs, c.freq) - c.gain_db) < 1e-4);
		if (kind == sp::EqBandKind::LowShelf) CHECK(std::abs(rbj_magnitude_db(ref, c.fs, 1e-6) - c.gain_db) < 1e-4);
		if (kind == sp::EqBandKind::HighShelf) CHECK(std::abs(rbj_magnitude_db(ref, c.fs, c.fs / 2) - c.gain_db) < 1e-4);
	}
}

TEST_CASE("a +3 dB side gain moves stereo_width_db by 3.00 dB") {
	const Stereo in = noise(48000, 1, 0.4);
	Stereo plain = in, wide = in;
	RtParams p;
	sp::StripProcessor a, b;
	run(a, p, plain, 256);
	p.side_gain = float(std::pow(10.0, 3.0 / 20));
	b.reset(p);
	run(b, p, wide, 256);
	CHECK(std::abs(stereo_width_db(wide) - stereo_width_db(plain) - 3.0) <= 0.01);
}

TEST_CASE("mono input: constant-power pan, 30 degrees reads balance -4.77 dB, centre is unity") {
	const Stereo src = noise(48000, 2, 0);
	auto render = [&](double pan) {
		Stereo s = src;
		std::fill(s.r.begin(), s.r.end(), 0.9f);  // a mono strip must ignore this
		RtParams p;
		p.pan = float(pan);
		sp::StripProcessor strip;
		strip.prepare(48000, sp::InputLayout::Mono);
		strip.reset(p);
		run(strip, p, s, 128);
		return s;
	};
	const double in = energy(src.l);

	// Spike #5: 30 degrees from hard left. Both outputs carry the same signal, so the spike's
	// K-weighting cancels out of R minus L.
	const Stereo at30 = render(30.0 / 45.0 - 1.0);
	const double balance_db = 10 * std::log10(energy(at30.r) / energy(at30.l));
	CHECK(std::abs(balance_db - 20 * std::log10(std::tan(std::numbers::pi / 6))) <= 0.01);
	CHECK(std::abs(balance_db - -4.77) <= 0.01);
	CHECK(std::abs((energy(at30.l) + energy(at30.r)) / in - 2.0) < 1e-5);

	const Stereo centre = render(0);
	for (std::size_t i = 0; i < src.l.size(); ++i) {
		CHECK(std::abs(centre.l[i] - src.l[i]) <= 1e-7f);
		CHECK(std::abs(centre.r[i] - src.l[i]) <= 1e-7f);
	}
	const Stereo right = render(1);
	CHECK(energy(right.l) == 0.0);
	CHECK(std::abs(energy(right.r) / in - 2.0) < 1e-5);
}

TEST_CASE("stereo input: balance attenuates only the far channel, by cos(|pan| * pi / 2)") {
	const Stereo src = noise(24000, 7, 0.5);
	for (double pan : {-1.0, -0.6, -1.0 / 3, 0.0, 0.25, 0.7, 1.0}) {
		CAPTURE(pan);
		Stereo s = src;
		RtParams p;
		p.pan = float(pan);
		sp::StripProcessor strip;
		strip.reset(p);
		run(strip, p, s, 128);
		const double far = std::cos(std::abs(double(p.pan)) * std::numbers::pi / 2);
		const double gl = pan < 0 ? 1.0 : far, gr = pan < 0 ? far : 1.0;
		for (std::size_t i = 0; i < src.l.size(); ++i) {
			REQUIRE(std::abs(s.l[i] - gl * src.l[i]) <= 1e-7);
			REQUIRE(std::abs(s.r[i] - gr * src.r[i]) <= 1e-7);
		}
		if (pan == -1.0) CHECK(energy(s.r) == 0.0);
		if (pan == 1.0) CHECK(energy(s.l) == 0.0);
	}
}

TEST_CASE("stereo input: no channel gain exceeds 1.0 anywhere in the pan range") {
	for (int i = 0; i <= 4000; ++i) {
		const double pan = -1.0 + i / 2000.0;
		const auto g = sp::StripProcessor::pan_gains(sp::InputLayout::Stereo, pan);
		CAPTURE(pan);
		REQUIRE(g[0] <= 1.0);
		REQUIRE(g[1] <= 1.0);
	}
	// The same through process(): DC 1.0 on both channels while pan ramps hard left to hard right
	// and back.
	sp::StripProcessor strip;
	RtParams p;
	p.pan = -1;
	p.ramp_samples = 24000;
	strip.reset(p);
	float lo = 1.0f;
	for (float target : {1.0f, -1.0f}) {
		p.pan = target;
		Stereo dc(24000);
		std::fill(dc.l.begin(), dc.l.end(), 1.0f);
		dc.r = dc.l;
		run(strip, p, dc, 100);
		for (std::size_t i = 0; i < dc.l.size(); ++i) {
			REQUIRE(dc.l[i] <= 1.0f);
			REQUIRE(dc.r[i] <= 1.0f);
			lo = std::min({lo, dc.l[i], dc.r[i]});
		}
	}
	CHECK(lo == 0.0f);  // the sweep really reached hard pan
}

TEST_CASE("a level ramp reaches its target in exactly ramp_samples") {
	constexpr std::uint32_t ramp = 2400;
	sp::StripProcessor strip;
	RtParams p;
	p.ramp_samples = ramp;
	strip.reset(p);
	p.level_gain = 0.5f;

	Stereo dc(4000);
	std::fill(dc.l.begin(), dc.l.end(), 1.0f);
	dc.r = dc.l;
	std::size_t done = 0;
	for (std::uint32_t block : {37u, 2362u}) {
		strip.process(p, dc.l.data() + done, dc.r.data() + done, block);
		done += block;
	}
	REQUIRE(done == ramp - 1);
	CHECK(strip.ramp_active());
	strip.process(p, dc.l.data() + done, dc.r.data() + done, 1);
	CHECK_FALSE(strip.ramp_active());
	strip.process(p, dc.l.data() + ramp, dc.r.data() + ramp, std::uint32_t(dc.l.size() - ramp));

	for (std::uint32_t k = 0; k < ramp - 1; ++k) {
		CAPTURE(k);
		CHECK(dc.l[k] > 0.5f);
		CHECK(std::abs(dc.l[k] - (1.0 - 0.5 * (k + 1) / ramp)) < 1e-6);
	}
	for (std::size_t k = ramp - 1; k < dc.l.size(); ++k) CHECK(dc.l[k] == 0.5f);

	// ramp_samples 0 jumps on the first sample.
	p.level_gain = 2.0f;
	p.ramp_samples = 0;
	float one[2] = {1.0f, 1.0f};
	strip.process(p, one, one + 1, 1);
	CHECK(one[0] == 2.0f);
}

TEST_CASE("an EQ ramp on the 64-sample grid jumps no more than the same ramp per sample, plus 1e-4") {
	RtParams from, to;
	from.ramp_samples = to.ramp_samples = 2400;
	from.eq = {{{100, 0, 0.71f}, {400, 0, 0.71f}, {1000, 0, 0.71f}, {3000, 0, 0.71f}, {8000, 0, 0.71f}}};
	// Every band moves by the step clamps: 3 dB, 1/3 octave, Q x1.5.
	for (std::size_t b = 0; b < to.eq.size(); ++b)
		to.eq[b] = {from.eq[b].freq_hz * std::cbrt(2.0f), b % 2 ? -3.0f : 3.0f, from.eq[b].q * 1.5f};

	auto render = [&](std::uint32_t control_block) {
		sp::StripProcessor strip(control_block);
		strip.reset(from);
		Stereo s(12000);
		for (std::size_t i = 0; i < s.l.size(); ++i) {
			const double t = double(i) / 48000;
			s.l[i] = float(0.4 * std::sin(2 * std::numbers::pi * 997 * t) + 0.3 * std::sin(2 * std::numbers::pi * 131 * t));
			s.r[i] = float(0.4 * std::sin(2 * std::numbers::pi * 2903 * t) + 0.3 * std::sin(2 * std::numbers::pi * 211 * t));
		}
		// Settle on `from`, then start the ramp off the grid (4900 is not a multiple of 64).
		strip.process(from, s.l.data(), s.r.data(), 4900);
		for (std::size_t i = 4900; i < s.l.size(); i += 100)
			strip.process(to, s.l.data() + i, s.r.data() + i, 100);
		return s;
	};
	const Stereo grid = render(64), per_sample = render(1);

	double worst = 0;
	for (std::size_t i = 4901; i < 4900 + 2400 + 128; ++i) {
		for (auto [g, ps] : {std::pair{&grid.l, &per_sample.l}, std::pair{&grid.r, &per_sample.r}}) {
			const double excess = std::abs((*g)[i] - (*g)[i - 1]) - std::abs((*ps)[i] - (*ps)[i - 1]);
			worst = std::max(worst, excess);
		}
	}
	CAPTURE(worst);
	CHECK(worst <= 1e-4);
}

TEST_CASE("denormal input and long silence leave no subnormal filter state") {
	RtParams p;
	p.eq = {{{60, 9, 2}, {300, -6, 4}, {1000, 12, 0.71f}, {5000, 6, 8}, {12000, -9, 0.71f}}};
	sp::StripProcessor strip;
	strip.reset(p);
	auto subnormal_state = [&] {
		for (const auto& band : strip.filter_state())
			for (const auto& ch : band)
				for (double v : ch)
					if (std::fpclassify(v) == FP_SUBNORMAL) return true;
		return false;
	};

	float l[32], r[32];
	const float tiny = std::numeric_limits<float>::denorm_min();
	for (int block = 0; block < 1500; ++block) {  // 1 s of denormal input
		for (int i = 0; i < 32; ++i) {
			l[i] = tiny * float((block + i) % 7 + 1);
			r[i] = -l[i];
		}
		strip.process(p, l, r, 32);
		REQUIRE_FALSE(subnormal_state());
	}
	Stereo burst = noise(4800, 3, 0.3);
	run(strip, p, burst, 32);
	for (int block = 0; block < 3000; ++block) {  // 2 s of silence after a loud burst
		std::fill(std::begin(l), std::end(l), 0.0f);
		std::fill(std::begin(r), std::end(r), 0.0f);
		strip.process(p, l, r, 32);
		REQUIRE_FALSE(subnormal_state());
		for (float v : l) REQUIRE(std::fpclassify(v) != FP_SUBNORMAL);
	}
	CHECK(l[31] == 0.0f);
}

TEST_CASE("output does not depend on how the host splits blocks") {
	RtParams a, b;
	a.ramp_samples = b.ramp_samples = 3000;
	b.level_gain = 0.7f;
	b.pan = 0.3f;
	b.side_gain = 1.6f;
	b.eq = {{{90, 4, 1}, {350, -3, 2}, {1500, 5, 0.5f}, {4200, -2, 3}, {11000, 6, 0.71f}}};
	const Stereo in = noise(16384, 4, 0.5);

	for (auto layout : {sp::InputLayout::Stereo, sp::InputLayout::Mono}) {
		CAPTURE(int(layout));
		Stereo fixed = in;
		sp::StripProcessor x;
		x.prepare(48000, layout);
		x.reset(a);
		run(x, b, fixed, 64);

		Stereo random = in;
		sp::StripProcessor y;
		y.prepare(48000, layout);
		y.reset(a);
		std::mt19937 rng(5);
		std::uniform_int_distribution<std::uint32_t> size(1, 512);
		for (std::size_t i = 0; i < in.l.size();) {
			const auto n = std::uint32_t(std::min<std::size_t>(size(rng), in.l.size() - i));
			y.process(b, random.l.data() + i, random.r.data() + i, n);
			i += n;
		}
		CHECK(random.l == fixed.l);
		CHECK(random.r == fixed.r);
	}
}

TEST_CASE("neutral parameters pass audio through") {
	const Stereo in = noise(4096, 6, 0.5);
	Stereo out = in;
	sp::StripProcessor strip;
	run(strip, RtParams{}, out, 100);
	for (std::size_t i = 0; i < in.l.size(); ++i) {
		CHECK(std::abs(out.l[i] - in.l[i]) <= 1e-7f);
		CHECK(std::abs(out.r[i] - in.r[i]) <= 1e-7f);
	}
}
