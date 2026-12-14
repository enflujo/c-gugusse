#include "Histogram.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hqcore {
namespace {

template <bool SumLevels>
void accumulate(std::array<HistogramChannel, 3> &channels, const uint8_t *row,
		const uint8_t *cfaRow, int start, int end, int shift) {
	for (int x = start; x < end; ++x) {
		uint16_t sample;
		std::memcpy(&sample, row + static_cast<size_t>(x) * sizeof(sample), sizeof(sample));
		const int value = (sample >> shift) & kRaw12White;
		auto &channel = channels[cfaRow[x & 1]];
		++channel.bins[value >> 4];
		++channel.samples;
		channel.clipped += value == kRaw12White;
		if constexpr (SumLevels)
			channel.levelSum += value;
	}
}

} // namespace

void accumulateRaw12HistogramRow(Histogram &out, const uint8_t *row, int width, int y,
				 const std::array<uint8_t, 4> &cfa, int shift) {
	const uint8_t *cfaRow = cfa.data() + 2 * (y & 1);
	accumulate<false>(out.fullFrame, row, cfaRow, 0, width, shift);
	if (const auto &area = out.area; area && y >= area->y && y < area->y + area->height)
		accumulate<true>(out.selected, row, cfaRow, area->x, area->x + area->width, shift);
}

WhiteReference measureWhiteReference(const Histogram &histogram) {
	if (!histogram.area)
		return {WhiteReferenceStatus::TooSmall};
	std::array<double, 3> signal{};
	for (size_t i = 0; i < signal.size(); ++i) {
		const auto &channel = histogram.selected[i];
		if (channel.samples < 64)
			return {WhiteReferenceStatus::TooSmall};
		if (channel.clipped)
			return {WhiteReferenceStatus::Clipped};
		signal[i] = static_cast<double>(channel.levelSum) / channel.samples -
			histogram.blackLevel;
	}
	if (*std::min_element(signal.begin(), signal.end()) < 64)
		return {WhiteReferenceStatus::TooDark};
	return {WhiteReferenceStatus::Ready, signal[1] / signal[0], signal[1] / signal[2]};
}

ExposureSuggestion recommendExposure(const Histogram &histogram, int actualUs, int minUs,
				     int maxUs) {
	const int black = histogram.blackLevel;
	if (!histogram.area || actualUs <= 0 || minUs <= 0 || minUs > maxUs ||
	    black < 0 || black >= kRaw12White)
		return {ExposureSuggestionStatus::NoData};
	int brightest = 0;
	bool clipped = false;
	for (const auto &channel : histogram.selected) {
		if (channel.samples < 64)
			return {ExposureSuggestionStatus::NoData};
		clipped |= channel.clipped > 0;
		const auto last = std::find_if(channel.bins.crbegin(), channel.bins.crend(),
					       [](uint32_t count) { return count > 0; });
		if (last == channel.bins.crend())
			return {ExposureSuggestionStatus::NoData};
		const int bin = kHistogramBins - 1 - (last - channel.bins.crbegin());
		brightest = std::max(brightest, (bin << 4) + 15);
	}

	if (clipped)
		return {ExposureSuggestionStatus::Clipped, std::clamp(actualUs / 2, minUs, maxUs)};
	const int signal = brightest - black;
	if (signal < 64)
		return {ExposureSuggestionStatus::LowSignal};

	// Approximate linear RAW scaling, leaving 10% of the usable range as headroom.
	const double target = 0.90 * (kRaw12White - black);
	const double estimated = std::clamp(actualUs * (target / signal), double(minUs), double(maxUs));
	return {ExposureSuggestionStatus::Ready, static_cast<int>(std::lround(estimated))};
}

} // namespace hqcore
