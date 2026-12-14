#include "HistogramWidget.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {
const QColor kBackground(28, 30, 35);
const QColor kGrid(62, 66, 76);
const QColor kText(219, 223, 230);
const std::array<QColor, 3> kChannelColors{
	QColor(255, 111, 110), QColor(110, 224, 153), QColor(117, 172, 255)};
const std::array<QString, 3> kChannelNames{"Red", "Green", "Blue"};

QString clipPercentage(const hqcore::HistogramChannel &channel) {
	if (channel.samples == 0)
		return "—";
	if (channel.clipped == 0)
		return "0%";
	const double percent = 100.0 * channel.clipped / channel.samples;
	if (percent < 0.01)
		return "<0.01%";
	if (percent > 99.99 && channel.clipped != channel.samples)
		return ">99.99%";
	return QLocale().toString(percent, 'f', 2) + '%';
}
} // namespace

HistogramWidget::HistogramWidget(QWidget *parent) : QWidget(parent) {
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	toolbar_ = new QWidget(this);
	auto *controls = new QHBoxLayout(toolbar_);
	controls->setContentsMargins(0, 0, 0, 4);
	selectButton_ = new QPushButton("Select area", toolbar_);
	selectButton_->setCheckable(true);
	selectButton_->setAutoDefault(false);
	fullFrameButton_ = new QPushButton("Full frame", toolbar_);
	fullFrameButton_->setAutoDefault(false);
	scopeLabel_ = new QLabel(toolbar_);
	fullFrameStatus_ = new QLabel(toolbar_);
	fullFrameStatus_->setMinimumWidth(fullFrameStatus_->fontMetrics().horizontalAdvance(
		"Full frame clipped: Red, Green, Blue"));
	fullFrameStatus_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	auto *exposureButton = new QToolButton(toolbar_);
	exposureButton->setText("Recommend exposure");
	exposureButton->setPopupMode(QToolButton::InstantPopup);
	auto *exposureMenu = new QMenu(exposureButton);
	exposureMenu->addAction("From film image", this,
		[this] { emit exposureRecommendationRequested(false); });
	exposureMenu->addAction("From clear negative base", this,
		[this] { emit exposureRecommendationRequested(true); });
	exposureButton->setMenu(exposureMenu);
	controls->addWidget(selectButton_);
	controls->addWidget(fullFrameButton_);
	controls->addWidget(scopeLabel_);
	controls->addStretch();
	controls->addWidget(exposureButton);
	controls->addWidget(fullFrameStatus_);
	layout->addWidget(toolbar_);
	layout->addStretch();
	setFixedHeight(159);
	setAccessibleName("RAW RGB histogram");
	setToolTip("The curves show the distribution of sampled RAW values. "
		   "The dashed line marks the sensor black level. "
		   "Clipped percentages count samples at the sensor's white level in each channel.");
	connect(selectButton_, &QPushButton::toggled, this, [this](bool selecting) {
		if (!selecting)
			selectionPrompt_.clear();
		updateSummary();
		emit selectionToggled(selecting);
	});
	connect(fullFrameButton_, &QPushButton::clicked, this, &HistogramWidget::fullFrameRequested);
	updateSummary();
}

void HistogramWidget::setArea(std::optional<hqcore::RawArea> area) {
	area_ = area;
	histogram_.reset();
	updateSummary();
	update();
}

void HistogramWidget::setData(hqcore::Histogram histogram) {
	if (histogram.area != area_)
		return;
	histogram_ = std::move(histogram);
	updateSummary();
	update();
}

void HistogramWidget::setSelecting(bool selecting, const QString &prompt) {
	selectionPrompt_ = prompt;
	selectButton_->setChecked(selecting);
	updateSummary();
}

void HistogramWidget::updateSummary() {
	const bool selecting = selectButton_->isChecked();
	fullFrameButton_->setEnabled(area_.has_value() || selecting);
	selectButton_->setText(selecting ? "Cancel selection" : "Select area");
	scopeLabel_->setText(selecting ?
		(selectionPrompt_.isEmpty() ? "Drag a box in the preview" : selectionPrompt_) :
		(area_ ? "Measuring selection" : "Measuring full frame"));

	QStringList clipped;
	if (histogram_) {
		const auto &channels = area_ ? histogram_->selected : histogram_->fullFrame;
		QStringList rates;
		for (size_t i = 0; i < channels.size(); ++i) {
			rates << kChannelNames[i] + " " + clipPercentage(channels[i]);
			if (histogram_->fullFrame[i].clipped)
				clipped << kChannelNames[i];
		}
		setAccessibleDescription("RAW highlights clipped: " + rates.join(", "));
	} else {
		setAccessibleDescription("Waiting for RAW data");
	}
	const QString fullFrameStatus = !area_ || !histogram_ ? QString() :
		(clipped.isEmpty() ? "Full frame: no clipping" : "Full frame clipped: " + clipped.join(", "));
	fullFrameStatus_->setText(fullFrameStatus);
}

void HistogramWidget::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	const QRect panel = rect().adjusted(0, toolbar_->geometry().bottom() + 1, 0, 0);
	painter.fillRect(panel, kBackground);

	const int lineHeight = painter.fontMetrics().height();
	const int clipWidth = std::max(painter.fontMetrics().horizontalAdvance("Clipped"),
				      painter.fontMetrics().horizontalAdvance(">99.99%"));
	const int left = panel.left() + 12 + painter.fontMetrics().horizontalAdvance("Green");
	const int right = panel.right() - clipWidth - 21;
	const QRect plot(QPoint(left, panel.top() + lineHeight + 5),
			 QPoint(right, panel.bottom() - lineHeight - 4));
	if (plot.width() < 2 || plot.height() < 3)
		return;
	painter.setPen(kText);
	painter.drawText(plot.left(), panel.top() + painter.fontMetrics().ascent() + 2,
			 "RAW histogram");
	painter.drawText(QRect(right + 12, panel.top() + 2, clipWidth, lineHeight),
			 Qt::AlignCenter, "Clipped");
	painter.drawText(QRect(plot.left(), plot.bottom() + 3, plot.width(), lineHeight),
			 Qt::AlignLeft, "Shadows");
	painter.drawText(QRect(plot.left(), plot.bottom() + 3, plot.width(), lineHeight),
			 Qt::AlignRight, "Highlights");

	const auto *channels = histogram_ ? &(area_ ? histogram_->selected : histogram_->fullFrame)
					  : nullptr;
	double maxFraction = 0;
	if (channels) {
		for (const auto &channel : *channels) {
			if (channel.samples) {
				const auto peak = *std::max_element(channel.bins.begin(), channel.bins.end());
				maxFraction = std::max(maxFraction, double(peak) / channel.samples);
			}
		}
	}
	const double scale = std::log1p(1024.0 * maxFraction);
	for (size_t i = 0; i < kChannelColors.size(); ++i) {
		const int top = plot.top() + static_cast<int>(i) * plot.height() / 3;
		const int bottom = plot.top() + static_cast<int>(i + 1) * plot.height() / 3 - 1;
		const QRect lane(QPoint(plot.left(), top), QPoint(plot.right(), bottom));
		const auto &color = kChannelColors[i];
		painter.setPen(kGrid);
		for (int grid = 0; grid <= 4; ++grid) {
			const int x = lane.left() + (lane.width() - 1) * grid / 4;
			painter.drawLine(x, top, x, bottom);
		}
		painter.drawLine(lane.bottomLeft(), lane.bottomRight());
		painter.setPen(color);
		painter.drawText(QRect(panel.left() + 6, top, left - panel.left() - 9, lane.height()),
				 Qt::AlignVCenter, kChannelNames[i]);

		if (!channels)
			continue;
		const auto &channel = (*channels)[i];
		painter.setPen(channel.clipped ? color : kText);
		painter.drawText(QRect(right + 12, top, clipWidth, lane.height()),
				 Qt::AlignCenter, clipPercentage(channel));
		if (channel.samples == 0 || scale <= 0)
			continue;

		QPainterPath distribution;
		distribution.moveTo(lane.bottomLeft());
		for (int bin = 0; bin < hqcore::kHistogramBins; ++bin) {
			const double x = lane.left() + double(bin) * (lane.width() - 1) /
				(hqcore::kHistogramBins - 1);
			const double fraction = double(channel.bins[bin]) / channel.samples;
			const double height = std::log1p(1024.0 * fraction) * (lane.height() - 1) / scale;
			distribution.lineTo(x, lane.bottom() - height);
		}
		distribution.lineTo(lane.bottomRight());
		distribution.closeSubpath();
		QColor fill = color;
		fill.setAlpha(115);
		painter.setRenderHint(QPainter::Antialiasing);
		painter.setBrush(fill);
		painter.setPen(QPen(color, 1));
		painter.drawPath(distribution);
		painter.setRenderHint(QPainter::Antialiasing, false);
		const int blackX = lane.left() + (lane.width() - 1) *
			std::clamp(histogram_->blackLevel, 0, hqcore::kRaw12White) / hqcore::kRaw12White;
		painter.setPen(QPen(kText, 1, Qt::DashLine));
		painter.drawLine(blackX, lane.top(), blackX, lane.bottom());
		if (channel.clipped) {
			painter.setPen(QPen(color, 2));
			painter.drawLine(lane.topRight(), lane.bottomRight());
		}
	}
}
