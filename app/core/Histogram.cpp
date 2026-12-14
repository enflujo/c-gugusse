#include "Histogram.h"

#include <cstring>

namespace hqcore {
namespace {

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
	}
}

} // namespace

void accumulateRaw12HistogramRow(Histogram &out, const uint8_t *row, int width, int y,
				 const std::array<uint8_t, 4> &cfa, int shift) {
	const uint8_t *cfaRow = cfa.data() + 2 * (y & 1);
	accumulate(out.fullFrame, row, cfaRow, 0, width, shift);
	if (const auto &area = out.area; area && y >= area->y && y < area->y + area->height)
		accumulate(out.selected, row, cfaRow, area->x, area->x + area->width, shift);
}

} // namespace hqcore
