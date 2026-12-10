#include "FocusPeaking.h"

#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {
// Sobel amplifies a luminance step by four. Use a fixed threshold so a
// uniformly soft frame cannot promote its strongest noise into highlights.
constexpr int kSobelThreshold = 192;
// Skip readings from nearly uniform areas, where sensor noise can dominate.
constexpr double kMinFocusScore = 2.0;
} // namespace

QRect focusRegion(QSize imageSize) {
	const int width = imageSize.width() / 2;
	const int height = imageSize.height() / 2;
	return {(imageSize.width() - width) / 2, (imageSize.height() - height) / 2,
		width, height};
}

std::optional<double> applyFocusPeaking(QImage &image, const QRect &region) {
	if (image.format() != QImage::Format_RGB888 || image.width() < 3 || image.height() < 3)
		return std::nullopt;

	const QImage luminance = image.convertToFormat(QImage::Format_Grayscale8);
	if (luminance.isNull())
		return std::nullopt;
	const int width = image.width();
	const QRect sample = region.intersected(image.rect().adjusted(1, 1, -1, -1));
	std::uint64_t energy = 0;
	for (int y = 1; y < image.height() - 1; ++y) {
		const auto *above = luminance.constScanLine(y - 1);
		const auto *row = luminance.constScanLine(y);
		const auto *below = luminance.constScanLine(y + 1);
		auto *pixel = image.scanLine(y) + 3;
		const bool insideSampleRows = y >= sample.top() && y <= sample.bottom();
		for (int x = 1; x < width - 1; ++x, pixel += 3) {
			const int left = above[x - 1] + 2 * row[x - 1] + below[x - 1];
			const int right = above[x + 1] + 2 * row[x + 1] + below[x + 1];
			const int top = above[x - 1] + 2 * above[x] + above[x + 1];
			const int bottom = below[x - 1] + 2 * below[x] + below[x + 1];
			const int dx = right - left;
			const int dy = bottom - top;
			const int gradientEnergy = dx * dx + dy * dy;
			if (insideSampleRows && x >= sample.left() && x <= sample.right())
				energy += gradientEnergy;
			if (gradientEnergy >= kSobelThreshold * kSobelThreshold) {
				pixel[0] = 57;
				pixel[1] = 255;
				pixel[2] = 101;
			}
		}
	}

	if (sample.isEmpty())
		return std::nullopt;
	const double pixels = static_cast<double>(sample.width()) * sample.height();
	return std::sqrt(energy / pixels) / 4.0;
}

FocusIndicator::FocusIndicator(QWidget *parent) : QWidget(parent) {
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(2);
	auto *row = new QHBoxLayout();
	row->addWidget(new QLabel("Focus", this));
	level_ = new QProgressBar(this);
	level_->setRange(0, 100);
	level_->setFormat("%p% of best");
	level_->setAccessibleName("Sharpness compared with best measured");
	row->addWidget(level_, 1);
	values_ = new QLabel(this);
	values_->setMinimumWidth(values_->fontMetrics().horizontalAdvance("Now 999.9  |  Best 999.9"));
	row->addWidget(values_);
	auto *resetButton = new QPushButton("Reset best", this);
	resetButton->setAutoDefault(false);
	connect(resetButton, &QPushButton::clicked, this, [this] { reset(); });
	row->addWidget(resetButton);
	layout->addLayout(row);
	layout->addWidget(new QLabel(
		"Click fine detail to zoom in. Turn the focus ring past the peak, then return to it.",
		this));
	setToolTip("Measures detail inside the box. Keep the same film frame and lighting "
		   "while comparing readings.");
	reset();
}

void FocusIndicator::reset(int settleMs) {
	settleMs_ = settleMs;
	resetTimer_.start();
	sampleIndex_ = sampleCount_ = 0;
	best_ = 0;
	level_->reset();
	values_->setText("Measuring…");
}

void FocusIndicator::showPaused() {
	level_->reset();
	values_->setText("Focus paused");
}

void FocusIndicator::updateScore(std::optional<double> score) {
	if (resetTimer_.elapsed() < settleMs_)
		return;

	if (!score || *score < kMinFocusScore) {
		sampleIndex_ = sampleCount_ = 0;
		level_->reset();
		values_->setText("Aim at fine detail");
		return;
	}

	// A three-frame median keeps isolated spikes out of the held peak.
	samples_[sampleIndex_] = *score;
	sampleIndex_ = (sampleIndex_ + 1) % samples_.size();
	if (sampleCount_ < static_cast<int>(samples_.size()))
		++sampleCount_;
	if (sampleCount_ < static_cast<int>(samples_.size()))
		return;
	auto ordered = samples_;
	std::sort(ordered.begin(), ordered.end());
	const double current = ordered[1];
	best_ = std::max(best_, current);
	level_->setValue(static_cast<int>(std::lround(100.0 * (current / best_))));
	values_->setText(QString("Now %1  |  Best %2").arg(current, 0, 'f', 1)
						      .arg(best_, 0, 'f', 1));
}
