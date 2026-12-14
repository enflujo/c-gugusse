#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace hqcore {

struct RawArea {
	int x;
	int y;
	int width;
	int height;

	bool operator==(const RawArea &) const = default;
};

// The plot groups neighbouring RAW codes for display. Clipping is counted
// separately at the exact sensor white code.
constexpr int kHistogramBins = 256;
constexpr int kRaw12White = 4095;
constexpr int kHistogramRowPeriod = 16;

struct HistogramChannel {
	std::array<uint32_t, kHistogramBins> bins{};
	uint32_t samples = 0;
	uint32_t clipped = 0;
	uint64_t levelSum = 0;
};

struct Histogram {
	std::optional<RawArea> area;
	int blackLevel = 256;
	std::array<HistogramChannel, 3> fullFrame{};
	std::array<HistogramChannel, 3> selected{};
};

void accumulateRaw12HistogramRow(Histogram &out, const uint8_t *row, int width, int y,
				 const std::array<uint8_t, 4> &cfa, int shift = 0);

enum class WhiteReferenceStatus { Ready, TooSmall, Clipped, TooDark };

struct WhiteReference {
	WhiteReferenceStatus status;
	double redGain = 1.0;
	double blueGain = 1.0;
};

WhiteReference measureWhiteReference(const Histogram &histogram);

enum class ExposureSuggestionStatus { Ready, Clipped, LowSignal, NoData };

struct ExposureSuggestion {
	ExposureSuggestionStatus status;
	int exposureUs = 0;
};

// Estimates a fixed shutter time from the selected area's brightest RAW channel.
ExposureSuggestion recommendExposure(const Histogram &histogram, int actualUs,
				     int minUs, int maxUs);

} // namespace hqcore
