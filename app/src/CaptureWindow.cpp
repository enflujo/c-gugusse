#include "CaptureWindow.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDebug>
#include <QDoubleSpinBox>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStatusBar>
#include <QStringList>
#include <QStyle>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>

#include "../core/AppPaths.h"
#include "../core/DngWriter.h"
#include "../core/ExportSettings.h"
#include "../core/FrameIndex.h"
#include "../core/JpegWriter.h"
#include "../core/Preferences.h"
#include "../core/SpeedAdapter.h"
#include "ClickableLabel.h"
#include "FocusPeaking.h"
#include "HistogramWidget.h"
#include "OtherSettingsDialog.h"
#include "ReleaseUpdater.h"

using hqcore::CameraControls;
using hqcore::CaptureFormat;
using hqcore::HqCamera;
using hqcore::LightController;

namespace {
constexpr int kHistogramAutoOffMs = 60 * 60 * 1000; // 1 hour
constexpr int kFocusSettleMs = 500;
constexpr auto kExposureMeasureSettle = std::chrono::milliseconds(500);
// Config files live in ~/.config/c-gugusse (see core/AppPaths.h); main()
// seeds any missing one from the installed defaults before this window opens.
const std::string kSettingsPath = hqcore::configFile("hq-camera-settings.json");
const std::string kPreferencesPath = hqcore::configFile("preferences.json");
const std::string kHardwareConfigPath = hqcore::configFile("hardwarecfg.json");
const std::string kFtpConfigPath = hqcore::configFile("ftp.json");
constexpr char kShmDir[] = "/dev/shm";
constexpr char kShmCompleteDir[] = "/dev/shm/complete";
const QString kCcwIconPath = QString::fromStdString(hqcore::assetFile("icons/ccw.png"));
const QString kCwIconPath = QString::fromStdString(hqcore::assetFile("icons/cw.png"));
const QString kPowerOnIconPath = QString::fromStdString(hqcore::assetFile("icons/powerOn.png"));
const QString kPowerOffIconPath = QString::fromStdString(hqcore::assetFile("icons/powerOff.png"));

// Longest exposure offered by the slider. The camera itself accepts more
// on paper, but longer than this makes no sense for a backlit film frame
// and would wreck the slider's resolution at the short end.
constexpr int kMaxSliderExposureUs = 100000;
constexpr int kJpegQuality = 95;

// Per-motor sensor indicator dot - polled rather than event-driven (see
// onSensorPollTimer()), 20Hz is far more than a human needs to perceive it
// as live.
constexpr int kSensorPollMs = 50;
constexpr char kSensorIndicatorOffStyle[] =
	"background-color: #444; border: 1px solid #222; border-radius: 7px;";
constexpr char kSensorIndicatorOnStyle[] =
	"background-color: #2ecc71; border: 1px solid #1e8449; border-radius: 7px;";

// Used only as the initial dropdown selection when no film format has
// been saved to preferences.json yet (or the saved one no longer exists
// in hardwarecfg.json) - see the constructor's film-format setup.
constexpr char kDefaultFilmFormatName[] = "35mm";
constexpr long kSequenceSettleDelayMs = 100; // step F
constexpr const char *kMotorNames[3] = {"feeder", "filmdrive", "pickup"};

constexpr const char *kCaptureFormatNames[2] = {"DNG", "JPG"};
constexpr const char *kCaptureFormatSuffixes[2] = {"dng", "jpg"};
// Reel direction combo items, index 0 = CCW (the default - what the
// sequence always used before this was selectable).
constexpr const char *kReelDirectionNames[2] = {"CCW", "CW"};

// Numpad motor jog/toggle shortcuts (see CaptureWindow::keyPressEvent):
// numpad 7/8/9 sit above 4/5/6 above 1/2/3, mirroring feeder/filmdrive/
// pickup's top-to-bottom row order in motorRows_ (MotorFeeder=0,
// MotorFilmdrive=1, MotorPickup=2 - if that enum's order ever changes,
// update motorIndex below to match), and left/middle/right within each
// row mirrors the left jog, power, and right jog buttons.
enum class MotorKeyAction { JogLeft, Toggle, JogRight };
struct MotorKeyMapping {
	int motorIndex;
	MotorKeyAction action;
};

std::optional<MotorKeyMapping> motorKeyMappingFor(int key) {
	switch (key) {
	case Qt::Key_7:
		return MotorKeyMapping{0, MotorKeyAction::JogLeft};
	case Qt::Key_8:
		return MotorKeyMapping{0, MotorKeyAction::Toggle};
	case Qt::Key_9:
		return MotorKeyMapping{0, MotorKeyAction::JogRight};
	case Qt::Key_4:
		return MotorKeyMapping{1, MotorKeyAction::JogLeft};
	case Qt::Key_5:
		return MotorKeyMapping{1, MotorKeyAction::Toggle};
	case Qt::Key_6:
		return MotorKeyMapping{1, MotorKeyAction::JogRight};
	case Qt::Key_1:
		return MotorKeyMapping{2, MotorKeyAction::JogLeft};
	case Qt::Key_2:
		return MotorKeyMapping{2, MotorKeyAction::Toggle};
	case Qt::Key_3:
		return MotorKeyMapping{2, MotorKeyAction::JogRight};
	default:
		return std::nullopt;
	}
}

// filmdrive's D+E split means D always advances exactly ignoreInitial
// steps by construction. A hole detected immediately after the sensor
// becomes eligible counts as a short advance.
constexpr long kFilmdriveShortFaultSteps = 2;

constexpr int kMaxPendingUploads = 4;
constexpr double kUploadBacklogFaultSeconds = 600.0; // 10 minutes
constexpr int kUploadBacklogPollMs = 2000;

int formatIndex(CaptureFormat f) { return f == CaptureFormat::Dng ? 0 : 1; }
} // namespace

CaptureWindow::CaptureWindow(QWidget *parent) : QMainWindow(parent) {
	qRegisterMetaType<std::optional<hqcore::Histogram>>();

	auto *central = new QWidget(this);
	auto *layout = new QVBoxLayout(central);

	auto *topRow = new QHBoxLayout();
	lightButton_ = new QPushButton("White light", central);
	lightButton_->setCheckable(true);
	topRow->addWidget(lightButton_);
	topRow->addSpacing(16);
	topRow->addWidget(new QLabel("Save as:", central));
	captureFormatCombo_ = new QComboBox(central);
	captureFormatCombo_->addItems({kCaptureFormatNames[0], kCaptureFormatNames[1]});
	captureFormatCombo_->setToolTip(
		"DNG: 12-bit raw sensor data. JPG: processed by the camera's ISP\n"
		"(white balance, brightness, contrast, saturation applied).");
	topRow->addWidget(captureFormatCombo_);
	topRow->addStretch(1);
	histogramToggleButton_ = new QPushButton("Histogram", central);
	histogramToggleButton_->setCheckable(true);
	topRow->addWidget(histogramToggleButton_);
	peakingButton_ = new QPushButton("Peaking", central);
	peakingButton_->setCheckable(true);
	peakingButton_->setToolTip("Highlight sharp edges and compare live focus with the best seen.");
	topRow->addWidget(peakingButton_);
	hFlipButton_ = new QPushButton("H-Flip", central);
	hFlipButton_->setCheckable(true);
	hFlipButton_->setToolTip("Flip the preview horizontally.\n"
				 "Also recorded in a captured DNG's Orientation tag.");
	topRow->addWidget(hFlipButton_);
	vFlipButton_ = new QPushButton("V-Flip", central);
	vFlipButton_->setCheckable(true);
	vFlipButton_->setToolTip("Flip the preview vertically.\n"
				 "Also recorded in a captured DNG's Orientation tag.");
	topRow->addWidget(vFlipButton_);
	invertButton_ = new QPushButton("Invert", central);
	invertButton_->setCheckable(true);
	invertButton_->setToolTip("Invert preview colours, for eyeballing a negative while "
				  "scanning.\nPreview only - never affects a captured file.");
	topRow->addWidget(invertButton_);
	saveSettingsButton_ = new QPushButton("Save Settings", central);
	topRow->addWidget(saveSettingsButton_);
	layout->addLayout(topRow);

	auto *projectRow = new QHBoxLayout();
	projectEdit_ = new QLineEdit(central);
	projectEdit_->setText(QDateTime::currentDateTime().toString("yyyyMMdd-HHmm"));
	projectRow->addWidget(new QLabel("Project:", central));
	projectRow->addWidget(projectEdit_, /*stretch=*/1);
	nextFrameLabel_ = new QLabel(central);
	nextFrameLabel_->setMinimumWidth(300);
	nextFrameLabel_->setToolTip(
		"The number the next captured frame gets. Numbering continues one past the "
		"highest frame already in the project's destination directory, so a reused "
		"project name is never overwritten.");
	projectRow->addSpacing(8);
	projectRow->addWidget(nextFrameLabel_);
	projectRow->addSpacing(16);
	projectRow->addWidget(new QLabel("Film format:", central));
	filmFormatCombo_ = new QComboBox(central);
	projectRow->addWidget(filmFormatCombo_);
	projectRow->addWidget(new QLabel("Reels:", central));
	reelDirectionCombo_ = new QComboBox(central);
	reelDirectionCombo_->addItem(QIcon(kCcwIconPath), kReelDirectionNames[0]);
	reelDirectionCombo_->addItem(QIcon(kCwIconPath), kReelDirectionNames[1]);
	reelDirectionCombo_->setToolTip(
		"Direction Feeder and Pickup turn when advancing manually or during a sequence.");
	// The popup list defaults to the combo's own width, which with the
	// icons is too narrow and elides "CCW" to dots - size it to its items.
	reelDirectionCombo_->view()->setMinimumWidth(
		reelDirectionCombo_->view()->sizeHintForColumn(0) + 16);
	projectRow->addWidget(reelDirectionCombo_);
	otherSettingsButton_ = new QPushButton("Other settings...", central);
	otherSettingsButton_->setToolTip(
		"Export mode (FTP upload / local copy), FTP server, motor directions.");
	projectRow->addWidget(otherSettingsButton_);
	layout->addLayout(projectRow);

	auto addControl = [](QGridLayout *grid, ControlSlider &control, const char *name,
			     const char *hint, int row, int firstColumn, QWidget *parent) {
		control.slider = new QSlider(Qt::Horizontal, parent);
		control.slider->setAccessibleName(name);
		control.slider->setToolTip(hint);
		control.label = new QLabel("--", parent);
		control.label->setMinimumWidth(48);
		control.scale = 100.0;
		auto *label = new QLabel(name, parent);
		label->setToolTip(hint);
		grid->addWidget(label, row, firstColumn);
		grid->addWidget(control.slider, row, firstColumn + 1);
		grid->addWidget(control.label, row, firstColumn + 2);
	};
	auto *controlsGrid = new QGridLayout();
	auto *exposureLabel = new QLabel("Exposure", central);
	exposureSlider_ = new QSlider(Qt::Horizontal, central);
	exposureSlider_->setAccessibleName("Exposure");
	exposureSlider_->setSingleStep(100);
	exposureSlider_->setPageStep(1000);
	exposureMs_ = new QDoubleSpinBox(central);
	exposureMs_->setAccessibleName("Exposure in milliseconds");
	exposureMs_->setDecimals(3);
	exposureMs_->setSuffix(" ms");
	exposureMs_->setSingleStep(0.1);
	exposureMs_->setKeyboardTracking(false);
	exposureMs_->setToolTip("Requested sensor exposure. The RAW histogram shows where "
				"the sensor clips in the selected area.");
	actualExposureLabel_ = new QLabel("Actual —", central);
	actualExposureLabel_->setMinimumWidth(
		actualExposureLabel_->fontMetrics().horizontalAdvance("Actual 100.000 ms"));
	actualExposureLabel_->setToolTip("Exposure reported by the sensor for the live frame.");
	whiteBalanceButton_ = new QPushButton("Set white balance…", central);
	whiteBalanceButton_->setAutoDefault(false);
	whiteBalanceButton_->setToolTip("Measure a neutral reference under the scanner's white light.");
	auto *advancedButton = new QPushButton("Advanced", central);
	advancedButton->setCheckable(true);
	advancedButton->setAutoDefault(false);
	controlsGrid->addWidget(exposureLabel, 0, 0);
	controlsGrid->addWidget(exposureSlider_, 0, 1);
	controlsGrid->addWidget(exposureMs_, 0, 2);
	controlsGrid->addWidget(actualExposureLabel_, 0, 3);
	controlsGrid->addWidget(whiteBalanceButton_, 0, 4);
	controlsGrid->addWidget(advancedButton, 0, 5);
	controlsGrid->setColumnStretch(1, 1);
	layout->addLayout(controlsGrid);

	auto *advancedControls = new QWidget(central);
	auto *advancedGrid = new QGridLayout(advancedControls);
	advancedGrid->setContentsMargins(0, 0, 0, 0);
	advancedGrid->addWidget(new QLabel("Manual white balance", advancedControls), 0, 0, 1, 7);
	addControl(advancedGrid, redGainControl_, "Red gain",
		   "Red multiplier for the preview and JPEG, also saved as DNG white balance.",
		   1, 0, advancedControls);
	addControl(advancedGrid, blueGainControl_, "Blue gain",
		   "Blue multiplier for the preview and JPEG, also saved as DNG white balance.",
		   1, 4, advancedControls);
	advancedGrid->addWidget(new QLabel("Normal preview and JPEG", advancedControls), 2, 0, 1, 7);
	addControl(advancedGrid, brightnessControl_, "Brightness",
		   "Tonal offset for the normal preview and JPEG. Neutral is 0.00.",
		   3, 0, advancedControls);
	addControl(advancedGrid, contrastControl_, "Contrast",
		   "Tonal contrast for the normal preview and JPEG. Neutral is 1.00.",
		   3, 4, advancedControls);
	addControl(advancedGrid, saturationControl_, "Saturation",
		   "Color intensity for the normal preview and JPEG. Neutral is 1.00.",
		   4, 0, advancedControls);
	advancedGrid->setColumnStretch(1, 1);
	advancedGrid->setColumnStretch(5, 1);
	advancedGrid->setColumnMinimumWidth(3, 16);
	advancedControls->hide();
	layout->addWidget(advancedControls);
	connect(advancedButton, &QPushButton::toggled, advancedControls, &QWidget::setVisible);
	connect(whiteBalanceButton_, &QPushButton::clicked, this, &CaptureWindow::selectWhiteReference);

	previewLabel_ = new ClickableLabel(central);
	previewLabel_->setAlignment(Qt::AlignCenter);
	// The preview takes whatever space the other rows leave: the pixmap is
	// re-scaled to the label on every frame, and Ignored stops the pixmap's
	// own size from feeding back into the layout (which would make the
	// window unable to shrink). The small minimum just keeps it usable.
	previewLabel_->setMinimumSize(320, 240);
	previewLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
	previewLabel_->setStyleSheet("background-color: black;");
	layout->addWidget(previewLabel_, /*stretch=*/1);

	focusIndicator_ = new FocusIndicator(central);
	focusIndicator_->hide();
	layout->addWidget(focusIndicator_);

	histogramWidget_ = new HistogramWidget(central);
	histogramWidget_->hide();
	layout->addWidget(histogramWidget_);

	setUpMotors(central, layout);

	auto *bottomRow = new QHBoxLayout();
	statusLabel_ = new QLabel(central);
	QFont statusFont = statusLabel_->font();
	statusFont.setPointSize(statusFont.pointSize() + 2);
	statusLabel_->setFont(statusFont);
	// Long messages wrap instead of widening the window past the screen
	// (which pushes the buttons on the right out of view).
	statusLabel_->setWordWrap(true);
	statusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	captureFrameButton_ = new QPushButton("Capture Frame", central);
	captureFrameButton_->setMinimumWidth(180);
	captureFrameButton_->setAutoDefault(true);
	captureFrameButton_->setDefault(true);
	sequenceButton_ = new QPushButton("Start Sequence", central);
	sequenceButton_->setMinimumWidth(160);
	emergencyStopButton_ = new QPushButton("EMERGENCY STOP", central);
	emergencyStopButton_->setMinimumWidth(160);
	emergencyStopButton_->setStyleSheet(
		"background-color: #c0392b; color: white; font-weight: bold;");
	quitButton_ = new QPushButton("Quit", central);
	quitButton_->setMinimumWidth(100);
	bottomRow->addWidget(statusLabel_, /*stretch=*/1);
	bottomRow->addWidget(captureFrameButton_);
	bottomRow->addWidget(sequenceButton_);
	bottomRow->addWidget(emergencyStopButton_);
	bottomRow->addWidget(quitButton_);
	layout->addLayout(bottomRow);

	setCentralWidget(central);
	setWindowTitle("Raspberry Pi HQ Camera Capture");

	histogramAutoOffTimer_ = new QTimer(this);
	histogramAutoOffTimer_->setSingleShot(true);
	histogramAutoOffTimer_->setInterval(kHistogramAutoOffMs);

	connect(this, &CaptureWindow::frameReady, this, &CaptureWindow::onFrameReady);
	connect(exposureSlider_, &QSlider::valueChanged, this, &CaptureWindow::onControlChanged);
	connect(exposureMs_, &QDoubleSpinBox::valueChanged, this, [this](double ms) {
		exposureSlider_->setValue(static_cast<int>(std::lround(ms * 1000.0)));
	});
	for (const ControlSlider *c :
	     {&redGainControl_, &blueGainControl_, &brightnessControl_,
	      &contrastControl_, &saturationControl_}) {
		connect(c->slider, &QSlider::valueChanged, this, &CaptureWindow::onControlChanged);
	}
	connect(captureFrameButton_, &QPushButton::clicked, this,
		&CaptureWindow::onCaptureFrameClicked);
	connect(this, &CaptureWindow::manualCaptureFinished, this,
		&CaptureWindow::onManualCaptureFinished);
	connect(histogramToggleButton_, &QPushButton::toggled, this,
		&CaptureWindow::onHistogramToggled);
	connect(histogramWidget_, &HistogramWidget::selectionToggled, this, [this](bool selecting) {
		previewLabel_->setAreaSelectionEnabled(selecting);
		if (!selecting) {
			selectingWhiteReference_ = false;
			if (exposureSelection_ && !exposureMeasurement_)
				statusBar()->clearMessage();
			exposureSelection_.reset();
		}
		if (selecting && camera_ && zoomed_) {
			zoomed_ = false;
			camera_->setZoom(std::nullopt);
			focusIndicator_->reset();
		}
	});
	connect(histogramWidget_, &HistogramWidget::fullFrameRequested, this, [this] {
		histogramWidget_->setSelecting(false);
		setHistogramArea(std::nullopt);
	});
	connect(histogramWidget_, &HistogramWidget::exposureRecommendationRequested, this,
		&CaptureWindow::requestExposureRecommendation);
	connect(previewLabel_, &ClickableLabel::areaSelected, this,
		&CaptureWindow::onHistogramAreaSelected);
	connect(peakingButton_, &QPushButton::toggled, this, [this](bool enabled) {
		focusIndicator_->reset(kFocusSettleMs);
		focusIndicator_->setVisible(enabled);
	});
	connect(lightButton_, &QPushButton::toggled, this, &CaptureWindow::onLightToggled);
	connect(hFlipButton_, &QPushButton::toggled, this, &CaptureWindow::onHFlipToggled);
	connect(vFlipButton_, &QPushButton::toggled, this, &CaptureWindow::onVFlipToggled);
	connect(invertButton_, &QPushButton::toggled, this, &CaptureWindow::onInvertToggled);
	connect(previewLabel_, &ClickableLabel::clicked, this, &CaptureWindow::onPreviewClicked);
	connect(saveSettingsButton_, &QPushButton::clicked, this,
		&CaptureWindow::onSaveSettingsClicked);
	connect(projectEdit_, &QLineEdit::editingFinished, this,
		&CaptureWindow::onProjectNameEdited);
	connect(sequenceButton_, &QPushButton::clicked, this,
		&CaptureWindow::onSequenceButtonClicked);
	indexUiTimer_ = new QTimer(this);
	indexUiTimer_->setInterval(500);
	connect(indexUiTimer_, &QTimer::timeout, this, &CaptureWindow::updateIndexUi);
	indexUiTimer_->start();
	connect(emergencyStopButton_, &QPushButton::clicked, this,
		&CaptureWindow::onEmergencyStopClicked);
	connect(quitButton_, &QPushButton::clicked, this, &QWidget::close);
	connect(this, &CaptureWindow::sequenceStatusChanged, this,
		&CaptureWindow::onSequenceStatusChanged);
	connect(this, &CaptureWindow::sequenceFinished, this, &CaptureWindow::onSequenceFinished);
	connect(this, &CaptureWindow::motorSpeedChanged, this, &CaptureWindow::onMotorSpeedChanged);
	connect(filmFormatCombo_, &QComboBox::currentIndexChanged, this,
		&CaptureWindow::onFilmFormatChanged);
	connect(otherSettingsButton_, &QPushButton::clicked, this,
		&CaptureWindow::onOtherSettingsClicked);
	connect(histogramAutoOffTimer_, &QTimer::timeout, this, [this] {
		histogramToggleButton_->setChecked(false);
		statusBar()->showMessage("Histogram auto-disabled after 1 hour to save CPU.", 5000);
	});

	light_ = LightController::open();
	if (!light_) {
		lightButton_->setEnabled(false);
		lightButton_->setToolTip("GPIO light control unavailable (no Pi GPIO chip found).");
	}

	std::filesystem::create_directories(kShmCompleteDir);
	applyExportSettings();

	const auto prefs = hqcore::Preferences::load(kPreferencesPath);

	const auto formatNames = hqcore::HardwareConfig::listFilmFormatNames(kHardwareConfigPath);
	if (formatNames && !formatNames->empty()) {
		for (const auto &name : *formatNames)
			filmFormatCombo_->addItem(QString::fromStdString(name));

		QString initialName;
		if (!prefs.filmFormat.empty() &&
		    filmFormatCombo_->findText(QString::fromStdString(prefs.filmFormat)) >= 0) {
			initialName = QString::fromStdString(prefs.filmFormat);
		} else if (filmFormatCombo_->findText(kDefaultFilmFormatName) >= 0) {
			initialName = kDefaultFilmFormatName;
		} else {
			initialName = filmFormatCombo_->itemText(0);
		}

		// Picking a default/fallback here isn't a "change" needing a
		// save.
		lastSavedFilmFormatName_ = initialName.toStdString();

		filmFormatCombo_->blockSignals(true);
		filmFormatCombo_->setCurrentText(initialName);
		filmFormatCombo_->blockSignals(false);
		applyFilmFormat(initialName);
	} else {
		filmFormatCombo_->setEnabled(false);
		filmFormatCombo_->setToolTip(
			QString("No film formats found in %1.").arg(QString::fromStdString(kHardwareConfigPath)));
		sequenceButton_->setEnabled(false);
		sequenceButton_->setToolTip(
			QString("Sequence unavailable: %1 has no film formats.")
				.arg(QString::fromStdString(kHardwareConfigPath)));
	}

	// Capture format: saved preference, else DNG (the full-quality one).
	{
		int index = 0;
		for (int i = 0; i < 2; ++i) {
			if (prefs.captureFormat == kCaptureFormatNames[i])
				index = i;
		}
		lastSavedCaptureFormat_ = kCaptureFormatNames[index];
		captureFormatCombo_->blockSignals(true);
		captureFormatCombo_->setCurrentIndex(index);
		captureFormatCombo_->blockSignals(false);
	}
	connect(captureFormatCombo_, &QComboBox::currentIndexChanged, this,
		&CaptureWindow::onCaptureFormatChanged);

	// Reel direction: saved preference, else CCW.
	{
		const int index = prefs.reelDirection == kReelDirectionNames[1] ? 1 : 0;
		lastSavedReelDirection_ = kReelDirectionNames[index];
		reelDirectionCombo_->setCurrentIndex(index);
	}

	sensorPollTimer_ = new QTimer(this);
	sensorPollTimer_->setInterval(kSensorPollMs);
	connect(sensorPollTimer_, &QTimer::timeout, this, &CaptureWindow::onSensorPollTimer);
	sensorPollTimer_->start();

	if (auto error = setUpCamera()) {
		exposureSlider_->setEnabled(false);
		exposureMs_->setEnabled(false);
		for (const ControlSlider *c :
		     {&redGainControl_, &blueGainControl_, &brightnessControl_,
		      &contrastControl_, &saturationControl_}) {
			c->slider->setEnabled(false);
		}
		captureFrameButton_->setEnabled(false);
		sequenceButton_->setEnabled(false);
		captureFormatCombo_->setEnabled(false);
		whiteBalanceButton_->setEnabled(false);
		histogramToggleButton_->setEnabled(false);
		peakingButton_->setEnabled(false);
		statusLabel_->setText(*error);
		QMessageBox::critical(this, "Camera setup failed", *error);
		return;
	}

	statusLabel_->setText("Ready. Adjust the camera controls, then capture.");
}

void CaptureWindow::enableUpdates() {
	const auto canUpdate = [this] {
		return !sequenceRunning_ && !manualCaptureRunning_ && !startWhenReady_ &&
		       std::none_of(motorRows_.begin(), motorRows_.end(), [](const auto &row) {
			       return row.motor && row.motor->isJogging();
		       });
	};
	updater_ = new ReleaseUpdater(*this, canUpdate);
	connect(updater_, &ReleaseUpdater::restartRequested, this, [this, canUpdate] {
		if (canUpdate())
			restartAfterUpdate_ = close();
		else
			QMessageBox::information(this, "Update installed", "Stop capture and motor activity before restarting.");
	});
}

CaptureWindow::~CaptureWindow() {
	// Make sure the sequence/capture threads (if any) are stopped and
	// joined before member destruction begins - they capture `this` and
	// touch motorRows_/camera_/etc, all of which must still be alive.
	emergencyStopRequested_ = true;
	gentleStopRequested_ = true;
	if (sequenceThread_.joinable())
		sequenceThread_.join();
	if (manualCaptureThread_.joinable())
		manualCaptureThread_.join();
	if (motorTestThread_.joinable())
		motorTestThread_.join();
	// A start-index lookup (see refreshStartIndex()) posts its result
	// back to `this`.
	QThreadPool::globalInstance()->waitForDone();
	// Stop the camera's callback thread before any widget goes away - it
	// emits signals on `this`.
	if (camera_)
		camera_->stop();
}

std::optional<QString> CaptureWindow::setUpCamera() {
	std::string error;
	camera_ = HqCamera::open(error);
	if (!camera_)
		return QString::fromStdString(error);

	const auto &range = camera_->ranges();
	const auto settings = hqcore::CameraSettings::load(kSettingsPath);

	auto setup = [](ControlSlider &c, double lo, double hi, double initial) {
		c.slider->blockSignals(true);
		c.slider->setRange(static_cast<int>(std::lround(lo * c.scale)),
				   static_cast<int>(std::lround(hi * c.scale)));
		c.slider->setValue(static_cast<int>(
			std::lround(std::clamp(initial, lo, hi) * c.scale)));
		c.slider->blockSignals(false);
	};
	// Slider ranges are the camera's own limits, trimmed to what is useful
	// (a 0-32 gain slider would leave the 1-4 region nearly unusable).
	const int maxExposure = std::min(range.exposureMaxUs, kMaxSliderExposureUs);
	{
		const QSignalBlocker sliderBlocker(exposureSlider_);
		const QSignalBlocker spinBlocker(exposureMs_);
		exposureSlider_->setRange(range.exposureMinUs, maxExposure);
		exposureSlider_->setValue(settings.exposureMicroseconds);
		exposureMs_->setRange(range.exposureMinUs / 1000.0, maxExposure / 1000.0);
	}
	setup(redGainControl_, std::max(range.gainMin, 0.1f), std::min(range.gainMax, 8.0f),
	      settings.redGain);
	setup(blueGainControl_, std::max(range.gainMin, 0.1f), std::min(range.gainMax, 8.0f),
	      settings.blueGain);
	setup(brightnessControl_, range.brightnessMin, range.brightnessMax, settings.brightness);
	setup(contrastControl_, range.contrastMin, std::min(range.contrastMax, 8.0f),
	      settings.contrast);
	setup(saturationControl_, range.saturationMin, std::min(range.saturationMax, 8.0f),
	      settings.saturation);
	updateControlLabels();
	// What is on the sliders now (possibly clamped into range) is the
	// baseline "saved" state.
	lastSavedSettings_ = currentSettings();
	camera_->setControls(currentControls());

	return startCameraStream(selectedCaptureFormat());
}

std::optional<QString> CaptureWindow::startCameraStream(CaptureFormat format) {
	focusIndicator_->reset(kFocusSettleMs);
	exposureMeasurement_.reset();
	cancelWhiteReferenceMeasurement();
	if (selectingWhiteReference_ || exposureSelection_)
		histogramWidget_->setSelecting(false);
	actualExposureLabel_->setText("Actual —");
	histogramWidget_->setArea(histogramArea_);
	std::string error;
	const bool ok = camera_->start(
		format,
		[this](hqcore::PreviewFrame frame, std::optional<hqcore::Histogram> histogram) {
			QImage image(frame.rgb.data(), frame.width, frame.height, frame.width * 3,
				     QImage::Format_RGB888);
			emit frameReady(image.copy(), frame.zoomed, frame.exposureUs, std::move(histogram));
		},
		error);
	if (!ok)
		return QString("Failed to start the camera: %1").arg(QString::fromStdString(error));
	if (const auto &area = histogramArea_;
	    area && (area->x + area->width > camera_->rawWidth() ||
		     area->y + area->height > camera_->rawHeight()))
		setHistogramArea(std::nullopt);
	return std::nullopt;
}

CameraControls CaptureWindow::currentControls() const {
	CameraControls c;
	c.exposureUs = exposureSlider_->value();
	c.redGain = static_cast<float>(redGainControl_.slider->value() / redGainControl_.scale);
	c.blueGain = static_cast<float>(blueGainControl_.slider->value() / blueGainControl_.scale);
	c.brightness =
		static_cast<float>(brightnessControl_.slider->value() / brightnessControl_.scale);
	c.contrast = static_cast<float>(contrastControl_.slider->value() / contrastControl_.scale);
	c.saturation =
		static_cast<float>(saturationControl_.slider->value() / saturationControl_.scale);
	return c;
}

hqcore::CameraSettings CaptureWindow::currentSettings() const {
	const CameraControls c = currentControls();
	hqcore::CameraSettings s;
	s.exposureMicroseconds = c.exposureUs;
	s.redGain = c.redGain;
	s.blueGain = c.blueGain;
	s.brightness = c.brightness;
	s.contrast = c.contrast;
	s.saturation = c.saturation;
	return s;
}

CaptureFormat CaptureWindow::selectedCaptureFormat() const {
	return captureFormatCombo_->currentIndex() == 0 ? CaptureFormat::Dng : CaptureFormat::Jpg;
}

void CaptureWindow::updateControlLabels() {
	const CameraControls c = currentControls();
	const QSignalBlocker spinBlocker(exposureMs_);
	exposureMs_->setValue(c.exposureUs / 1000.0);
	redGainControl_.label->setText(QString::number(c.redGain, 'f', 2) + "×");
	blueGainControl_.label->setText(QString::number(c.blueGain, 'f', 2) + "×");
	brightnessControl_.label->setText(QString::number(c.brightness, 'f', 2));
	contrastControl_.label->setText(QString::number(c.contrast, 'f', 2));
	saturationControl_.label->setText(QString::number(c.saturation, 'f', 2));
}

void CaptureWindow::onControlChanged() {
	exposureMeasurement_.reset();
	updateControlLabels();
	if (camera_)
		camera_->setControls(currentControls());
	focusIndicator_->reset(kFocusSettleMs);
}

void CaptureWindow::onCaptureFormatChanged(int) {
	if (!camera_)
		return;
	// The stream set differs per format (JPG adds a full-resolution
	// processed stream), so switching means restarting the camera.
	const bool wasZoomed = zoomed_;
	zoomed_ = false;
	camera_->setZoom(std::nullopt);
	statusLabel_->setText("Switching capture format...");
	if (auto error = startCameraStream(selectedCaptureFormat())) {
		statusLabel_->setText(*error);
		QMessageBox::critical(this, "Camera restart failed", *error);
		captureFrameButton_->setEnabled(false);
		sequenceButton_->setEnabled(false);
		whiteBalanceButton_->setEnabled(false);
		return;
	}
	whiteBalanceButton_->setEnabled(true);
	Q_UNUSED(wasZoomed);
	statusLabel_->setText(QString("Saving as %1.").arg(
		kCaptureFormatNames[formatIndex(selectedCaptureFormat())]));
}

void CaptureWindow::stopCameraForFault() {
	// HqCamera::stop() blocks briefly - a GUI-thread stall here is accepted
	// since this only runs right as a fault is reported, not on any hot
	// path.
	if (camera_)
		camera_->stop();
	focusIndicator_->showPaused();
	exposureMeasurement_.reset();
	cancelWhiteReferenceMeasurement();
	actualExposureLabel_->setText("Actual —");
	histogramWidget_->setSelecting(false);
	histogramWidget_->setArea(histogramArea_);
	previewLabel_->clear();
	previewLabel_->setText(
		"Camera stopped: sequence fault.\nAcknowledge the fault dialog to resume.");
	previewLabel_->setStyleSheet("background-color: black; color: #e74c3c;");
	captureFrameButton_->setEnabled(false);
	sequenceButton_->setEnabled(false);
	whiteBalanceButton_->setEnabled(false);
}

void CaptureWindow::resumeCameraAfterFaultAcknowledged() {
	previewLabel_->setStyleSheet("background-color: black;");
	if (auto error = startCameraStream(selectedCaptureFormat())) {
		previewLabel_->setText("Camera restart failed - restart the application.");
		QMessageBox::critical(this, "Camera restart failed",
				      *error + "\nRestart the application.");
		return; // leave the capture buttons disabled
	}
	captureFrameButton_->setEnabled(true);
	sequenceButton_->setEnabled(filmFormat_.has_value());
	whiteBalanceButton_->setEnabled(true);
}

void CaptureWindow::onFrameReady(QImage image, bool zoomed, int exposureUs,
				 std::optional<hqcore::Histogram> histogram) {
	if (exposureUs > 0)
		actualExposureLabel_->setText(QString("Actual %1 ms").arg(
			QLocale().toString(exposureUs / 1000.0, 'f', 3)));
	else
		actualExposureLabel_->setText("Actual —");
	// Preview-only orientation/colour toggles (see the members' comment in
	// the header) - never touch the raw frame data, just what's drawn.
	if (hFlip_ || vFlip_)
		image = image.mirrored(hFlip_, vFlip_);
	if (invertPreview_)
		image.invertPixels();
	QRect region;
	if (peakingButton_->isChecked()) {
		const bool paused = sequenceRunning_ || !focusIndicator_->isEnabled() ||
			std::ranges::any_of(manualJogging_, [](bool jogging) { return jogging; });
		if (paused)
			focusIndicator_->showPaused();
		else if (zoomed == zoomed_) {
			region = focusRegion(image.size());
			focusIndicator_->updateScore(applyFocusPeaking(image, region));
		}
	}

	QPixmap preview = QPixmap::fromImage(image).scaled(
		previewLabel_->contentsRect().size(), Qt::KeepAspectRatio, Qt::FastTransformation);
	if (!region.isEmpty() && !preview.isNull()) {
		const double sx = static_cast<double>(preview.width()) / image.width();
		const double sy = static_cast<double>(preview.height()) / image.height();
		const QRectF box(region.x() * sx, region.y() * sy, region.width() * sx,
				 region.height() * sy);
		QPainter painter(&preview);
		painter.setPen(QPen(Qt::black, 3));
		painter.drawRect(box);
		painter.setPen(QPen(Qt::white, 1, Qt::DashLine));
		painter.drawRect(box);
	}
	if (histogramToggleButton_->isChecked() && histogramArea_ && !zoomed &&
	    !preview.isNull() && camera_->rawWidth() > 0 && camera_->rawHeight() > 0) {
		const auto &area = *histogramArea_;
		const double sx = static_cast<double>(preview.width()) / camera_->rawWidth();
		const double sy = static_cast<double>(preview.height()) / camera_->rawHeight();
		const int x = hFlip_ ? camera_->rawWidth() - area.x - area.width : area.x;
		const int y = vFlip_ ? camera_->rawHeight() - area.y - area.height : area.y;
		const QRectF box(x * sx, y * sy, area.width * sx, area.height * sy);
		QPainter painter(&preview);
		painter.setPen(QPen(Qt::black, 4));
		painter.drawRect(box);
		painter.setPen(QPen(QColor(100, 222, 250), 2));
		painter.drawRect(box);
	}
	previewLabel_->setPixmap(preview);
	displayedZoomed_ = zoomed;
	displayedHFlip_ = hFlip_;
	displayedVFlip_ = vFlip_;

	if (histogram && histogramToggleButton_->isChecked()) {
		if (whiteReferenceArea_ && histogram->area == whiteReferenceArea_)
			showWhiteBalanceRecommendation(*histogram);
		if (exposureMeasurement_ && histogram->area == histogramArea_ && exposureUs > 0 &&
		    std::chrono::steady_clock::now() >= exposureSampleAfter_)
			showExposureRecommendation(*histogram, exposureUs);
		histogramWidget_->setData(std::move(*histogram));
	}
}

void CaptureWindow::onHistogramToggled(bool enabled) {
	exposureMeasurement_.reset();
	cancelWhiteReferenceMeasurement();
	histogramWidget_->setSelecting(false);
	histogramWidget_->setArea(histogramArea_);
	histogramWidget_->setVisible(enabled);
	if (camera_)
		camera_->setHistogramEnabled(enabled);
	if (enabled)
		histogramAutoOffTimer_->start();
	else
		histogramAutoOffTimer_->stop();
}

void CaptureWindow::setHistogramArea(std::optional<hqcore::RawArea> area) {
	exposureMeasurement_.reset();
	whiteReferenceArea_.reset();
	histogramArea_ = area;
	histogramWidget_->setArea(area);
	if (camera_)
		camera_->setHistogramArea(area);
}

QRect CaptureWindow::previewImageRect() const {
	return QStyle::alignedRect(previewLabel_->layoutDirection(), previewLabel_->alignment(),
				   previewLabel_->pixmap().size(), previewLabel_->contentsRect());
}

void CaptureWindow::onHistogramAreaSelected(QRect selection) {
	if (!camera_ || displayedZoomed_)
		return;
	const QRect imageRect = previewImageRect();
	selection = selection.intersected(imageRect);
	if (selection.width() < 8 || selection.height() < 8)
		return;

	const double sx = static_cast<double>(camera_->rawWidth()) / imageRect.width();
	const double sy = static_cast<double>(camera_->rawHeight()) / imageRect.height();
	const int left = static_cast<int>(std::floor((selection.left() - imageRect.left()) * sx));
	const int top = static_cast<int>(std::floor((selection.top() - imageRect.top()) * sy));
	const int right = std::min(camera_->rawWidth(),
		static_cast<int>(std::ceil((selection.right() + 1 - imageRect.left()) * sx)));
	const int bottom = std::min(camera_->rawHeight(),
		static_cast<int>(std::ceil((selection.bottom() + 1 - imageRect.top()) * sy)));
	if (right - left < 2 || bottom - top < hqcore::kHistogramRowPeriod)
		return;

	const int x = displayedHFlip_ ? camera_->rawWidth() - right : left;
	const int y = displayedVFlip_ ? camera_->rawHeight() - bottom : top;
	const hqcore::RawArea area{x, y, right - left, bottom - top};
	if (selectingWhiteReference_) {
		measureWhiteReference(area);
	} else {
		setHistogramArea(area);
		if (exposureSelection_)
			startExposureMeasurement(*exposureSelection_);
	}
	histogramWidget_->setSelecting(false);
}

void CaptureWindow::requestExposureRecommendation(bool negative) {
	if (!camera_ || !camera_->isStreaming() || sequenceRunning_ || manualCaptureRunning_ ||
	    std::ranges::any_of(manualJogging_, [](bool jogging) { return jogging; })) {
		statusBar()->showMessage("Stop the film before measuring exposure.", 5000);
		return;
	}
	if (light_ && light_->current() != LightController::Color::White) {
		statusBar()->showMessage("Turn on White light before measuring exposure.", 5000);
		return;
	}
	cancelWhiteReferenceMeasurement();
	exposureMeasurement_.reset();
	histogramWidget_->setSelecting(false);
	const auto reference = negative ? ExposureReference::NegativeBase : ExposureReference::FilmImage;
	if (!negative && histogramArea_) {
		startExposureMeasurement(reference);
		return;
	}
	exposureSelection_ = reference;
	histogramWidget_->setSelecting(true, negative ? "Select clear film base" : "Select the film image");
	if (negative)
		statusBar()->showMessage("Select developed negative without an image. Keep perforations "
					 "and bare light outside the box.");
	else
		statusBar()->showMessage("Select the part of the film image you want to keep.");
}

void CaptureWindow::startExposureMeasurement(ExposureReference reference) {
	exposureMeasurement_ = reference;
	exposureSampleAfter_ = std::chrono::steady_clock::now() + kExposureMeasureSettle;
	statusBar()->showMessage("Measuring RAW exposure…", 4000);
}

void CaptureWindow::showExposureRecommendation(const hqcore::Histogram &histogram, int actualUs) {
	const auto reference = *exposureMeasurement_;
	exposureMeasurement_.reset();
	if (sequenceRunning_ || manualCaptureRunning_ ||
	    (light_ && light_->current() != LightController::Color::White) ||
	    std::ranges::any_of(manualJogging_, [](bool jogging) { return jogging; }))
		return;

	const auto result = hqcore::recommendExposure(histogram, actualUs,
		exposureSlider_->minimum(), exposureSlider_->maximum());
	using Status = hqcore::ExposureSuggestionStatus;
	if (result.status == Status::NoData || result.status == Status::LowSignal) {
		statusBar()->showMessage(result.status == Status::NoData ?
			"Select a larger area and measure again." :
			"The RAW signal is too low. Raise exposure or choose a brighter reference.", 7000);
		return;
	}
	const bool clipped = result.status == Status::Clipped;
	if (clipped && result.exposureUs >= actualUs) {
		statusBar()->showMessage("The selected area clips at the shortest exposure.", 7000);
		return;
	}
	const QString time = QLocale().toString(result.exposureUs / 1000.0, 'f', 3);
	const QString sample = reference == ExposureReference::NegativeBase ?
		"the negative base" : "the film image";
	QString message = clipped ?
		QString("RAW clips in %1. Try %2 ms, then measure again.").arg(sample, time) :
		QString("Suggested exposure for %1 is %2 ms. Check the RAW histogram "
			"on a representative frame before scanning.").arg(sample, time);
	if (!clipped && result.exposureUs == exposureSlider_->maximum())
		message += "\n\nThis is the longest exposure available.";
	else if (!clipped && result.exposureUs == exposureSlider_->minimum())
		message += "\n\nThis is the shortest exposure available.";
	auto *dialog = new QMessageBox(QMessageBox::Information, "Exposure recommendation",
		message, QMessageBox::Cancel, this);
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	const auto *useButton = dialog->addButton(clipped ? "Try exposure" : "Use exposure",
						 QMessageBox::AcceptRole);
	connect(dialog, &QMessageBox::buttonClicked, this,
		[this, useButton, exposureUs = result.exposureUs](QAbstractButton *button) {
			if (button == useButton && !sequenceRunning_ && !manualCaptureRunning_)
				exposureSlider_->setValue(exposureUs);
		});
	dialog->open();
}

void CaptureWindow::selectWhiteReference() {
	if (!camera_ || !camera_->isStreaming() || sequenceRunning_ || manualCaptureRunning_)
		return;
	if (light_ && light_->current() != LightController::Color::White) {
		statusBar()->showMessage("Turn on White light before setting white balance.", 6000);
		return;
	}
	cancelWhiteReferenceMeasurement();
	exposureMeasurement_.reset();
	if (selectingWhiteReference_ || exposureSelection_)
		histogramWidget_->setSelecting(false);
	QMessageBox reference(QMessageBox::Information, "Set white balance",
		"With the gate empty, measure the light at the center automatically. "
		"With film in the gate, select a patch of bare backlight or a neutral "
		"transmission target. Keep film and its orange base outside the sample.",
		QMessageBox::Cancel, this);
	const auto *centerButton = reference.addButton("Measure center", QMessageBox::ActionRole);
	const auto *selectButton = reference.addButton("Select reference area", QMessageBox::ActionRole);
	reference.setDefaultButton(QMessageBox::Cancel);
	reference.exec();
	if (reference.clickedButton() != centerButton && reference.clickedButton() != selectButton)
		return;

	histogramToggleButton_->setChecked(true);
	if (reference.clickedButton() == centerButton) {
		histogramWidget_->setSelecting(false);
		const int width = camera_->rawWidth() / 4;
		const int height = camera_->rawHeight() / 4;
		measureWhiteReference({(camera_->rawWidth() - width) / 2,
				       (camera_->rawHeight() - height) / 2, width, height});
		return;
	}
	selectingWhiteReference_ = true;
	histogramWidget_->setSelecting(true);
	statusBar()->showMessage("Draw a box over the neutral reference.", 8000);
}

void CaptureWindow::measureWhiteReference(hqcore::RawArea area) {
	whiteReferenceArea_ = area;
	camera_->setHistogramArea(area);
	statusBar()->showMessage("Measuring the neutral reference…", 5000);
}

void CaptureWindow::cancelWhiteReferenceMeasurement() {
	if (!whiteReferenceArea_)
		return;
	whiteReferenceArea_.reset();
	camera_->setHistogramArea(histogramArea_);
}

void CaptureWindow::showWhiteBalanceRecommendation(const hqcore::Histogram &histogram) {
	cancelWhiteReferenceMeasurement();
	if (sequenceRunning_ || manualCaptureRunning_ ||
	    (light_ && light_->current() != LightController::Color::White) ||
	    std::ranges::any_of(manualJogging_, [](bool jogging) { return jogging; }))
		return;

	const auto balance = hqcore::measureWhiteReference(histogram);
	switch (balance.status) {
	case hqcore::WhiteReferenceStatus::TooSmall:
		statusBar()->showMessage("Select a larger neutral area and try again.", 7000);
		return;
	case hqcore::WhiteReferenceStatus::Clipped:
		statusBar()->showMessage("Reference is clipped. Lower exposure and sample it again.", 7000);
		return;
	case hqcore::WhiteReferenceStatus::TooDark:
		statusBar()->showMessage("Reference is too dark. Raise exposure and sample it again.", 7000);
		return;
	case hqcore::WhiteReferenceStatus::Ready:
		break;
	}
	const int red = static_cast<int>(std::lround(balance.redGain * redGainControl_.scale));
	const int blue = static_cast<int>(std::lround(balance.blueGain * blueGainControl_.scale));
	if (red < redGainControl_.slider->minimum() || red > redGainControl_.slider->maximum() ||
	    blue < blueGainControl_.slider->minimum() || blue > blueGainControl_.slider->maximum()) {
		statusBar()->showMessage("Reference is outside the white balance range. "
					 "Check the target and lighting.", 7000);
		return;
	}
	auto *recommendation = new QMessageBox(QMessageBox::Information, "Recommended white balance",
		"Apply the balance measured from this reference. The same balance will be used "
		"for the rest of the scan.", QMessageBox::Cancel, this);
	recommendation->setAttribute(Qt::WA_DeleteOnClose);
	recommendation->setDetailedText(QString("Red gain: %1×\nBlue gain: %2×")
		.arg(balance.redGain, 0, 'f', 2).arg(balance.blueGain, 0, 'f', 2));
	const auto *applyButton = recommendation->addButton("Apply balance", QMessageBox::AcceptRole);
	recommendation->setDefaultButton(QMessageBox::Cancel);
	connect(recommendation, &QMessageBox::buttonClicked, this,
		[this, applyButton, red, blue](QAbstractButton *button) {
			if (button != applyButton || sequenceRunning_ || manualCaptureRunning_)
				return;
			{
				const QSignalBlocker redBlocker(redGainControl_.slider);
				const QSignalBlocker blueBlocker(blueGainControl_.slider);
				redGainControl_.slider->setValue(red);
				blueGainControl_.slider->setValue(blue);
			}
			onControlChanged();
			statusBar()->showMessage("White balance set. Use Save Settings to keep it.", 7000);
		});
	recommendation->open();
}

void CaptureWindow::onLightToggled(bool on) {
	exposureMeasurement_.reset();
	if (light_)
		light_->set(on ? LightController::Color::White : LightController::Color::Off);
	if (!on) {
		cancelWhiteReferenceMeasurement();
		if (selectingWhiteReference_ || exposureSelection_)
			histogramWidget_->setSelecting(false);
	}
	focusIndicator_->reset(kFocusSettleMs);
}

void CaptureWindow::onHFlipToggled(bool enabled) {
	hFlip_ = enabled;
	focusIndicator_->reset();
}

void CaptureWindow::onVFlipToggled(bool enabled) {
	vFlip_ = enabled;
	focusIndicator_->reset();
}

void CaptureWindow::onInvertToggled(bool enabled) {
	invertPreview_ = enabled;
	focusIndicator_->reset();
}

void CaptureWindow::onPreviewClicked(QPoint pos) {
	if (!camera_)
		return;

	if (zoomed_) {
		zoomed_ = false;
		camera_->setZoom(std::nullopt);
		focusIndicator_->reset();
		return;
	}

	if (previewLabel_->pixmap().isNull() || displayedZoomed_)
		return;
	const QRect imageRect = previewImageRect();
	if (!imageRect.contains(pos))
		return;

	// Use the orientation of the frame the operator clicked. A flip toggle
	// may have changed since that frame arrived.
	const int x = displayedHFlip_ ? imageRect.right() - pos.x() : pos.x() - imageRect.left();
	const int y = displayedVFlip_ ? imageRect.bottom() - pos.y() : pos.y() - imageRect.top();
	const int sensorX = static_cast<int>((x + 0.5) / imageRect.width() * camera_->rawWidth());
	const int sensorY = static_cast<int>((y + 0.5) / imageRect.height() * camera_->rawHeight());
	zoomed_ = true;
	camera_->setZoom(std::make_pair(sensorX, sensorY));
	focusIndicator_->reset();
}

void CaptureWindow::onSaveSettingsClicked() {
	const hqcore::CameraSettings current = currentSettings();
	const std::string currentFilmFormat =
		filmFormatCombo_ ? filmFormatCombo_->currentText().toStdString() : std::string();
	const std::string currentCaptureFormat =
		kCaptureFormatNames[formatIndex(selectedCaptureFormat())];
	const std::string currentReelDirection =
		kReelDirectionNames[reelDirectionCombo_->currentIndex()];

	const bool cameraChanged = !(current == lastSavedSettings_);
	const bool prefsChanged = currentFilmFormat != lastSavedFilmFormatName_ ||
				  currentCaptureFormat != lastSavedCaptureFormat_ ||
				  currentReelDirection != lastSavedReelDirection_;
	if (!cameraChanged && !prefsChanged) {
		statusBar()->showMessage("Nothing to save.", 3000);
		return;
	}

	bool ok = true;

	if (cameraChanged) {
		if (current.save(kSettingsPath))
			lastSavedSettings_ = current;
		else
			ok = false;
	}

	if (prefsChanged) {
		hqcore::Preferences prefs;
		prefs.filmFormat = currentFilmFormat;
		prefs.captureFormat = currentCaptureFormat;
		prefs.reelDirection = currentReelDirection;
		if (prefs.save(kPreferencesPath)) {
			lastSavedFilmFormatName_ = currentFilmFormat;
			lastSavedCaptureFormat_ = currentCaptureFormat;
			lastSavedReelDirection_ = currentReelDirection;
		} else {
			ok = false;
		}
	}

	statusBar()->showMessage(ok ? "Settings saved." : "Failed to save settings.",
				  ok ? 3000 : 5000);
}

bool CaptureWindow::hasUnsavedSettings() const {
	if (!camera_)
		return false;
	if (!(currentSettings() == lastSavedSettings_))
		return true;
	if (filmFormatCombo_ &&
	    filmFormatCombo_->currentText().toStdString() != lastSavedFilmFormatName_) {
		return true;
	}
	if (kReelDirectionNames[reelDirectionCombo_->currentIndex()] != lastSavedReelDirection_)
		return true;
	return kCaptureFormatNames[formatIndex(selectedCaptureFormat())] != lastSavedCaptureFormat_;
}

hqcore::MotorDirection CaptureWindow::selectedReelDirection() const {
	return reelDirectionCombo_->currentIndex() == 1 ? hqcore::MotorDirection::Cw
							: hqcore::MotorDirection::Ccw;
}

bool CaptureWindow::anyHardwareOn() const {
	if (light_ && light_->current() != LightController::Color::Off)
		return true;
	for (const auto &row : motorRows_) {
		if (row.motor && row.motor->isEnabled())
			return true;
	}
	return false;
}

void CaptureWindow::turnOffAllHardware() {
	if (light_)
		light_->set(LightController::Color::Off);
	for (auto &row : motorRows_) {
		if (row.motor && row.motor->isEnabled())
			row.motor->disable();
	}
}

void CaptureWindow::closeEvent(QCloseEvent *event) {
	if (updater_ && updater_->busy()) {
		event->ignore();
		return;
	}
	// Same path for the Quit button, the window's close box, and Alt+F4 -
	// all of them end up here. quitButton_ is disabled during a sequence,
	// but Alt+F4/the close box aren't, so this is the one place that has
	// to actually refuse the close.
	if (sequenceRunning_) {
		QMessageBox::warning(this, "Sequence running",
				      "A sequence is currently running. Stop it before exiting.");
		event->ignore();
		return;
	}

	if (hasUnsavedSettings()) {
		const auto choice = QMessageBox::warning(
			this, "Unsaved settings",
			"Camera, film format or capture format settings have changed but haven't "
			"been saved. Save before exiting?",
			QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
			QMessageBox::Save);
		if (choice == QMessageBox::Cancel) {
			event->ignore();
			return;
		}
		if (choice == QMessageBox::Save)
			onSaveSettingsClicked();
	}

	if (anyHardwareOn()) {
		QMessageBox box(this);
		box.setIcon(QMessageBox::Question);
		box.setWindowTitle("Motors / light on");
		box.setText("A motor is enabled and/or the light is on.\n"
			    "Turn everything off before exiting, or leave it as is?");
		QPushButton *turnOffButton = box.addButton("Turn Off", QMessageBox::AcceptRole);
		box.addButton("Leave As Is", QMessageBox::DestructiveRole);
		QPushButton *cancelButton = box.addButton(QMessageBox::Cancel);
		box.setDefaultButton(turnOffButton);
		box.exec();
		if (box.clickedButton() == cancelButton) {
			event->ignore();
			return;
		}
		if (box.clickedButton() == turnOffButton)
			turnOffAllHardware();
	}

	event->accept();
}

bool CaptureWindow::captureAndStage(std::atomic<bool> *abort, QString &fileName) {
	std::lock_guard<std::mutex> lock(captureMutex_);
	if (!camera_ || (abort && *abort))
		return false;

	auto still = camera_->captureStill();
	if (!still)
		return false;

	const int index = still->format == CaptureFormat::Dng ? 0 : 1;
	const int frameNumber = frameCount_.load();
	fileName = QString("%1.%2")
			   .arg(frameNumber, 5, 10, QChar('0'))
			   .arg(kCaptureFormatSuffixes[index]);
	// Write to /dev/shm/<NNNNN>.<ext>, then rename into
	// /dev/shm/complete/ once the write is done - the rename is atomic
	// (same tmpfs), so FtpUploader (watching the complete/ dir) never
	// sees a partially-written file. Matches ../GugusseRoller's
	// captureCycle().
	const std::string tempPath = QString("%1/%2").arg(kShmDir, fileName).toStdString();
	const std::string finalPath = QString("%1/%2").arg(kShmCompleteDir, fileName).toStdString();

	bool ok;
	if (still->format == CaptureFormat::Dng) {
		hqcore::DngMetadata meta;
		meta.cfaPattern = still->cfaPattern;
		meta.blackLevel = still->blackLevel;
		meta.whiteLevel = still->whiteLevel;
		meta.redGain = still->redGain;
		meta.blueGain = still->blueGain;
		meta.hasCcm = still->hasCcm;
		meta.ccm = still->ccm;
		meta.hFlip = hFlip_;
		meta.vFlip = vFlip_;
		meta.description = QString("exposure %1us, red gain %2, blue gain %3")
					   .arg(still->exposureUs)
					   .arg(still->redGain, 0, 'f', 3)
					   .arg(still->blueGain, 0, 'f', 3)
					   .toStdString();
		ok = hqcore::writeDng(tempPath, still->width, still->height, still->raw, meta);
	} else {
		ok = hqcore::writeJpegFromYuv420(tempPath, still->width, still->height,
						      still->y.data(), still->yStride,
						      still->u.data(), still->v.data(),
						      still->uvStride, kJpegQuality);
	}

	if (ok && std::rename(tempPath.c_str(), finalPath.c_str()) != 0)
		ok = false;
	// Advance only if refreshStartIndex() didn't re-seed the counter
	// (project name changed) while this frame was being written.
	if (ok) {
		int expected = frameNumber;
		frameCount_.compare_exchange_strong(expected, frameNumber + 1);
	}
	return ok;
}

void CaptureWindow::onCaptureFrameClicked() {
	if (!camera_ || manualCaptureRunning_)
		return;
	if (indexLookupPending_) {
		statusLabel_->setText("Checking the project directory for existing frames - "
				      "try again in a moment.");
		return;
	}
	if (manualCaptureThread_.joinable())
		manualCaptureThread_.join();

	captureFrameButton_->setEnabled(false);
	captureFormatCombo_->setEnabled(false);
	sequenceButton_->setEnabled(false);
	statusLabel_->setText("Capturing...");
	manualCaptureRunning_ = true;
	whiteBalanceButton_->setEnabled(false);
	exposureMeasurement_.reset();
	cancelWhiteReferenceMeasurement();
	if (selectingWhiteReference_ || exposureSelection_)
		histogramWidget_->setSelecting(false);

	manualCaptureThread_ = std::thread([this] {
		// Light the film for the capture if the operator hasn't already;
		// restore the previous state afterwards. (captureStill() only
		// accepts frames exposed after this point, so the LED is on for
		// the whole exposure.)
		const bool lightWasOn = light_ && light_->current() != LightController::Color::Off;
		if (light_ && !lightWasOn)
			light_->set(LightController::Color::White);

		QString fileName;
		const bool ok = captureAndStage(nullptr, fileName);

		if (light_ && !lightWasOn)
			light_->set(LightController::Color::Off);
		emit manualCaptureFinished(
			ok, ok ? QString("Saved: %1/%2").arg(kShmCompleteDir, fileName)
			       : QString("Capture failed."));
	});
}

void CaptureWindow::onManualCaptureFinished(bool ok, QString message) {
	manualCaptureRunning_ = false;
	statusLabel_->setText(message);
	if (!ok)
		QMessageBox::critical(this, "Capture failed", message);
	if (!sequenceRunning_) {
		captureFrameButton_->setEnabled(true);
		captureFormatCombo_->setEnabled(true);
		sequenceButton_->setEnabled(filmFormat_.has_value());
		whiteBalanceButton_->setEnabled(true);
	}
}

void CaptureWindow::onProjectNameEdited() {
	if (ftpUploader_)
		ftpUploader_->setProjectName(projectEdit_->text().toStdString());
	if (localMover_)
		localMover_->setProjectName(projectEdit_->text().toStdString());
	// editingFinished also fires on plain focus-out - only a real change
	// of project needs its directory checked.
	if (projectEdit_->text().toStdString() != lastIndexedProject_)
		refreshStartIndex();
}

void CaptureWindow::refreshStartIndex() {
	const std::string project = projectEdit_->text().toStdString();
	lastIndexedProject_ = project;
	const uint64_t generation = ++indexLookupGeneration_;
	cancelStartWhenReady("Start cancelled: the project or export settings changed.");
	indexLookupFailed_ = false;

	// Same source of truth as applyExportSettings(): the destination is
	// whatever the active exporter writes to. With no usable exporter
	// nothing lands anywhere, so there's nothing to continue from.
	const auto settings = hqcore::ExportSettings::load(kHardwareConfigPath);
	const bool local = settings.mode == hqcore::ExportSettings::Mode::Local;
	std::optional<hqcore::FtpConfig> ftp;
	if (!local)
		ftp = hqcore::FtpConfig::load(kFtpConfigPath);
	if (!local && !ftp) {
		indexLookupPending_ = false;
		updateIndexUi();
		return;
	}

	indexLookupPending_ = true;
	indexLookupStart_ = std::chrono::steady_clock::now();
	indexLookupTimeoutSec_ = local ? 0 : hqcore::kFtpLookupTimeoutSeconds;
	statusBar()->showMessage("Checking the project directory for existing frames...");
	updateIndexUi();

	const std::vector<std::string> extensions(std::begin(kCaptureFormatSuffixes),
						  std::end(kCaptureFormatSuffixes));
	const std::string destination =
		local ? settings.localPath + "/" + project : ftp->baseUrl() + "/" + project;
	// A network listing can take a while when the server is unreachable,
	// hence off the GUI thread; captures are held until it reports (see
	// indexLookupPending_).
	QThreadPool::globalInstance()->start([this, generation, local, settings, ftp, project,
					      extensions, destination] {
		const hqcore::IndexLookup lookup =
			local ? hqcore::lookupNextIndexLocal(settings.localPath, project,
							     kShmCompleteDir, extensions)
			      : hqcore::lookupNextIndexFtp(*ftp, project, kShmCompleteDir, extensions);
		QMetaObject::invokeMethod(
			this,
			[this, generation, lookup, destination] {
				if (generation != indexLookupGeneration_)
					return; // the project changed again - a newer lookup follows
				indexLookupPending_ = false;
				const QString where = QString::fromStdString(destination);
				if (lookup.ok) {
					frameCount_ = lookup.next;
					updateIndexUi();
					statusBar()->showMessage(
						lookup.next == 0
							? QString("%1: %2 - starting at frame 0.")
								  .arg(where,
								       lookup.existed ? "no frames yet"
										      : "new project")
							: QString("%1 already holds frames up to %2 - "
								  "continuing at frame %3.")
								  .arg(where)
								  .arg(lookup.next - 1)
								  .arg(lookup.next),
						8000);
					if (startWhenReady_) {
						startWhenReady_ = false;
						startSequence();
					}
					return;
				}
				indexLookupFailed_ = true;
				startWhenReady_ = false; // never start on a guessed number
				updateIndexUi();
				statusBar()->clearMessage();
				QMessageBox::warning(
					this, "Could not check the project directory",
					QString("Could not check %1 for existing frames:\n%2\n\n"
						"Numbering continues at frame %3, which may overwrite "
						"frames already there. To check again, fix the problem "
						"and re-enter the project name, or save the \"Other "
						"settings\".")
						.arg(where,
						     QString::fromStdString(lookup.error))
						.arg(frameCount_.load()));
			},
			Qt::QueuedConnection);
	});
}

void CaptureWindow::applyExportSettings() {
	// Only one exporter may drain /dev/shm/complete, and destroying the
	// old one first also lets a transfer in flight finish.
	ftpUploader_.reset();
	localMover_.reset();

	const auto settings = hqcore::ExportSettings::load(kHardwareConfigPath);
	const std::string project = projectEdit_->text().toStdString();
	if (settings.mode == hqcore::ExportSettings::Mode::Local) {
		localMover_.emplace(settings.localPath, kShmCompleteDir, project);
		projectEdit_->setToolTip(QString("Frames are moved to %1/<project> (local copy).")
						 .arg(QString::fromStdString(settings.localPath)));
	} else if (auto ftpConfig = hqcore::FtpConfig::load(kFtpConfigPath)) {
		ftpUploader_.emplace(std::move(*ftpConfig), kShmCompleteDir, project);
		projectEdit_->setToolTip("Frames are uploaded into a directory of this name on "
					  "the FTP server.");
	} else {
		projectEdit_->setToolTip(
			QString("FTP upload unavailable (%1 missing or invalid) - "
				"captures still save to %2. See \"Other settings...\".")
				.arg(QString::fromStdString(kFtpConfigPath), kShmCompleteDir));
	}

	// A different destination (or first start) - continue its numbering.
	refreshStartIndex();
}

void CaptureWindow::runMotorTest(int motorIndex, bool invert, bool calibrate,
				 std::function<void(bool)> done) {
	if (motorIndex < 0 || motorIndex >= static_cast<int>(motorRows_.size()) ||
	    !motorRows_[motorIndex].motor) {
		done(false);
		return;
	}
	if (motorTestThread_.joinable())
		motorTestThread_.join();

	motorTestThread_ = std::thread([this, motorIndex, invert, calibrate, done = std::move(done)] {
		hqcore::Motor &motor = *motorRows_[motorIndex].motor;
		const bool oldInvert = motor.config().invert;
		const bool wasEnabled = motor.isEnabled();

		// About 1000 steps at up to 1000 steps/s (as in
		// ../GugusseRoller's blind test move), gently ramped by
		// advanceFixedSteps(). Always "clockwise": the operator judges
		// the physical direction and ticks "invert" accordingly.
		const double speed = calibrate ? hqcore::kCalibrationPulseRate
						: std::min(motor.config().maxSpeed, 1000.0);
		const double speed2 = calibrate ? speed
			: std::min(speed, std::max(motor.config().minSpeed, speed / 5.0));
		// advanceFixedSteps counts both edges. Each calibration pulse is a full cycle.
		const long transitions = calibrate ? 2L * hqcore::kCalibrationPulses : 1000L;
		std::atomic<bool> noAbort{false};

		motor.setInvert(invert);
		if (!wasEnabled)
			motor.enable();
		const bool ok = motor.advanceFixedSteps(hqcore::MotorDirection::Cw, transitions,
						       speed2, speed, speed2, noAbort);
		if (!wasEnabled)
			motor.disable();
		motor.setInvert(oldInvert);

		QMetaObject::invokeMethod(this, [done, ok] { done(ok); }, Qt::QueuedConnection);
	});
}

void CaptureWindow::onOtherSettingsClicked() {
	if (sequenceRunning_)
		return;

	OtherSettingsDialog::Values initial;
	for (auto &row : motorRows_) {
		if (row.motor)
			row.motor->stopJog();
	}
	numpadJogActive_ = {};
	manualJogging_ = {};
	initial.exportSettings = hqcore::ExportSettings::load(kHardwareConfigPath);
	initial.ftp = hqcore::FtpConfig::loadForEditing(kFtpConfigPath);
	// The direction flags shown come from the file rather than the open
	// Motor objects, so a motor that failed to open (no GPIO) still
	// round-trips its value untouched.
	const auto hwConfig = hqcore::HardwareConfig::load(kHardwareConfigPath);
	std::array<bool, 3> motorAvailable{};
	if (hwConfig) {
		initial.invert = {hwConfig->feeder.invert, hwConfig->filmdrive.invert,
				  hwConfig->pickup.invert};
		initial.microstepping = {hwConfig->feeder.microstepping, hwConfig->filmdrive.microstepping,
					 hwConfig->pickup.microstepping};
		for (int i = 0; i < 3; ++i)
			motorAvailable[i] = motorRows_[i].motor.has_value();
	}

	OtherSettingsDialog dialog(
		initial, motorAvailable,
		[this](int motor, bool invert, bool calibrate, std::function<void(bool)> done) {
			runMotorTest(motor, invert, calibrate, std::move(done));
		},
		this);
	focusIndicator_->setEnabled(false);
	const auto result = dialog.exec();
	focusIndicator_->setEnabled(true);
	focusIndicator_->reset(kFocusSettleMs);
	if (result != QDialog::Accepted)
		return;

	const auto values = dialog.values();
	QStringList failures;
	const bool ftpChanged = values.ftp != initial.ftp;
	const bool exportChanged = values.exportSettings != initial.exportSettings;
	if (ftpChanged && !values.ftp.save(kFtpConfigPath))
		failures << QString("Could not write %1.").arg(QString::fromStdString(kFtpConfigPath));
	if (exportChanged && !values.exportSettings.save(kHardwareConfigPath))
		failures << QString("Could not write the export mode to %1.").arg(QString::fromStdString(kHardwareConfigPath));
	if (hwConfig && (values.invert != initial.invert || values.microstepping != initial.microstepping)) {
		if (!hqcore::HardwareConfig::saveMotorSettings(kHardwareConfigPath, values.invert,
							       values.microstepping)) {
			failures << QString("Could not write the motor settings to %1.")
					    .arg(QString::fromStdString(kHardwareConfigPath));
		} else if (const auto updated = hqcore::HardwareConfig::load(kHardwareConfigPath)) {
			const std::array configs{updated->feeder, updated->filmdrive, updated->pickup};
			for (int i = 0; i < 3; ++i) {
				if (auto &motor = motorRows_[i].motor) {
					motor->setInvert(configs[i].invert);
					motor->setSpeedLimits(configs[i].minSpeed, configs[i].maxSpeed);
				}
			}
			applyFilmFormat(filmFormatCombo_->currentText());
		} else {
			failures << "The new motor settings could not be loaded.";
		}
	}

	if (ftpChanged || exportChanged)
		applyExportSettings();

	if (!failures.isEmpty()) {
		QMessageBox::warning(this, "Settings not fully saved", failures.join("\n"));
		statusBar()->showMessage("Some settings could not be saved.", 5000);
		return;
	}
	statusBar()->showMessage(
		values.exportSettings.mode == hqcore::ExportSettings::Mode::Local
			? QString("Settings saved - exporting to %1/%2.")
				  .arg(QString::fromStdString(values.exportSettings.localPath),
				       projectEdit_->text())
			: QString("Settings saved - exporting via FTP."),
		5000);
}

bool CaptureWindow::applyFilmFormat(const QString &name) {
	filmFormat_ =
		hqcore::HardwareConfig::loadFilmFormat(kHardwareConfigPath, name.toStdString());
	if (!filmFormat_) {
		sequenceButton_->setEnabled(false);
		sequenceButton_->setToolTip(
			QString("Sequence unavailable: %1 has no valid \"%2\" film format.")
				.arg(QString::fromStdString(kHardwareConfigPath), name));
		return false;
	}

	sequenceButton_->setEnabled(true);
	sequenceButton_->setToolTip(QString());

	// Show the configured starting speed - runSequenceLoop's
	// motorSpeedChanged emissions take over once a sequence actually
	// runs and adaptation kicks in.
	if (motorRows_[MotorFeeder].speedLabel) {
		motorRows_[MotorFeeder].speedLabel->setText(
			QString("%1 sps").arg(filmFormat_->feeder.speed, 0, 'f', 0));
	}
	if (motorRows_[MotorPickup].speedLabel) {
		motorRows_[MotorPickup].speedLabel->setText(
			QString("%1 sps").arg(filmFormat_->pickup.speed, 0, 'f', 0));
	}
	return true;
}

void CaptureWindow::onFilmFormatChanged(int index) {
	Q_UNUSED(index);
	if (filmFormatCombo_)
		applyFilmFormat(filmFormatCombo_->currentText());
}

void CaptureWindow::keyPressEvent(QKeyEvent *event) {
	if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
	    captureFrameButton_->isEnabled()) {
		captureFrameButton_->click();
		return;
	}

	if (!sequenceRunning_ && (event->modifiers() & Qt::KeypadModifier) && !event->isAutoRepeat() &&
	    isMotorControlButtonFocused()) {
		if (auto mapping = motorKeyMappingFor(event->key())) {
			MotorRow &row = motorRows_[mapping->motorIndex];
			if (row.motor) {
				switch (mapping->action) {
				case MotorKeyAction::JogLeft:
					numpadJogActive_[mapping->motorIndex] =
						startManualJog(mapping->motorIndex, hqcore::MotorDirection::Ccw);
					break;
				case MotorKeyAction::JogRight:
					numpadJogActive_[mapping->motorIndex] =
						startManualJog(mapping->motorIndex, hqcore::MotorDirection::Cw);
					break;
				case MotorKeyAction::Toggle:
					onMotorPowerClicked(mapping->motorIndex);
					break;
				}
			}
			return;
		}
	}

	QMainWindow::keyPressEvent(event);
}

void CaptureWindow::keyReleaseEvent(QKeyEvent *event) {
	// Deliberately not gated on isMotorControlButtonFocused() here - see
	// the override's declaration in the header for why: a jog must stop
	// on release even if focus moved away while the key was held.
	if (!event->isAutoRepeat()) {
		if (auto mapping = motorKeyMappingFor(event->key());
		    mapping && mapping->action != MotorKeyAction::Toggle &&
		    numpadJogActive_[mapping->motorIndex]) {
			numpadJogActive_[mapping->motorIndex] = false;
			stopManualJog(mapping->motorIndex);
			return;
		}
	}

	QMainWindow::keyReleaseEvent(event);
}

bool CaptureWindow::isMotorControlButtonFocused() const {
	QWidget *focused = QApplication::focusWidget();
	if (!focused)
		return false;
	for (const auto &row : motorRows_) {
		if (focused == row.leftJogButton || focused == row.powerButton ||
		    focused == row.rightJogButton) {
			return true;
		}
	}
	return false;
}

bool CaptureWindow::startManualJog(int motorIndex, hqcore::MotorDirection direction) {
	auto &motor = motorRows_[motorIndex].motor;
	if (sequenceRunning_ || !motor || !motor->isEnabled())
		return false;

	// The reels' right button advances in the selected winding direction.
	// Filmdrive uses its physical rotation directions for both buttons.
	if (motorIndex != MotorFilmdrive && selectedReelDirection() == hqcore::MotorDirection::Ccw)
		direction = direction == hqcore::MotorDirection::Cw ? hqcore::MotorDirection::Ccw
							    : hqcore::MotorDirection::Cw;
	exposureMeasurement_.reset();
	motor->startJog(direction);
	manualJogging_[motorIndex] = true;
	return true;
}

void CaptureWindow::stopManualJog(int motorIndex) {
	if (auto &motor = motorRows_[motorIndex].motor)
		motor->stopJog();
	if (manualJogging_[motorIndex]) {
		manualJogging_[motorIndex] = false;
		focusIndicator_->reset(kFocusSettleMs);
	}
}

void CaptureWindow::setUpMotors(QWidget *central, QVBoxLayout *layout) {
	auto hwConfig = hqcore::HardwareConfig::load(kHardwareConfigPath);
	if (!hwConfig) {
		layout->addWidget(new QLabel(
			QString("Motor controls unavailable (%1 missing or invalid).")
				.arg(QString::fromStdString(kHardwareConfigPath)),
			central));
		return;
	}

	// filmdrive stops instantly on release (desired feel for the
	// sprocket-driven transport); feeder/pickup decelerate instead
	// (reel inertia/tension makes an instant stop harsh) - see
	// core/Motor.h. feeder/pickup also start already enabled (never
	// disabled even momentarily during startup) so launching the app
	// never drops the film tension they're already holding; filmdrive
	// starts disabled, which is fine since it isn't holding any tension.
	struct MotorSpec {
		const char *label;
		const hqcore::MotorConfig &config;
		bool decelerateOnStop;
		bool startEnabled;
	};
	const MotorSpec specs[3] = {
		{"Feeder", hwConfig->feeder, true, true},
		{"Filmdrive", hwConfig->filmdrive, false, false},
		{"Pickup", hwConfig->pickup, true, true},
	};
	const QIcon ccwIcon(kCcwIconPath);
	const QIcon cwIcon(kCwIconPath);
	const QIcon powerOnIcon(kPowerOnIconPath);
	const QIcon powerOffIcon(kPowerOffIconPath);

	// All three motors on one row, in the machine's physical order
	// (feeder left, filmdrive middle, pickup right).
	auto *motorsRow = new QHBoxLayout();
	motorsRow->setSpacing(16);
	layout->addLayout(motorsRow);

	for (int i = 0; i < 3; ++i) {
		MotorRow &row = motorRows_[i];
		const bool isFilmdrive = i == MotorFilmdrive;
		row.motor = hqcore::Motor::open(specs[i].config, specs[i].decelerateOnStop,
						     specs[i].startEnabled);

		auto *rowLayout = new QHBoxLayout();

		row.sensorIndicator = new QLabel(central);
		row.sensorIndicator->setFixedSize(14, 14);
		row.sensorIndicator->setStyleSheet(kSensorIndicatorOffStyle);
		rowLayout->addWidget(row.sensorIndicator);

		auto *nameLabel = new QLabel(specs[i].label, central);
		rowLayout->addWidget(nameLabel);

		row.leftJogButton = new QPushButton(central);
		row.leftJogButton->setIcon(ccwIcon);
		row.leftJogButton->setToolTip(isFilmdrive ? "Jog counterclockwise" : "Reverse reel");
		rowLayout->addWidget(row.leftJogButton);

		row.powerButton = new QPushButton(central);
		row.powerButton->setIcon(row.motor && row.motor->isEnabled() ? powerOnIcon
									      : powerOffIcon);
		rowLayout->addWidget(row.powerButton);

		row.rightJogButton = new QPushButton(central);
		row.rightJogButton->setIcon(cwIcon);
		row.rightJogButton->setToolTip(isFilmdrive ? "Jog clockwise" : "Advance reel");
		rowLayout->addWidget(row.rightJogButton);

		row.speedLabel = new QLabel(central);
		row.speedLabel->setMinimumWidth(62);
		row.speedLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		// Only feeder/pickup have an adaptive speed (SpeedAdapter) -
		// filmdrive runs advanceFixedSteps/advanceUntilSensor at a
		// fixed speed, so its label just says so instead of showing a
		// number that would never change and could look broken.
		row.speedLabel->setText(i == MotorFilmdrive ? "fixed" : "--");
		rowLayout->addWidget(row.speedLabel);
		rowLayout->addStretch(1);

		motorsRow->addLayout(rowLayout, 1);

		if (!row.motor) {
			row.leftJogButton->setEnabled(false);
			row.powerButton->setEnabled(false);
			row.rightJogButton->setEnabled(false);
			continue;
		}

		// Press-and-hold jog for enabled motors.
		connect(row.leftJogButton, &QPushButton::pressed, this, [this, i] {
			startManualJog(i, hqcore::MotorDirection::Ccw);
		});
		connect(row.leftJogButton, &QPushButton::released, this, [this, i] {
			stopManualJog(i);
		});
		connect(row.rightJogButton, &QPushButton::pressed, this, [this, i] {
			startManualJog(i, hqcore::MotorDirection::Cw);
		});
		connect(row.rightJogButton, &QPushButton::released, this, [this, i] {
			stopManualJog(i);
		});
		connect(row.powerButton, &QPushButton::clicked, this,
			[this, i] { onMotorPowerClicked(i); });
	}
}

void CaptureWindow::onSensorPollTimer() {
	for (auto &row : motorRows_) {
		if (!row.motor || !row.sensorIndicator)
			continue;
		const bool triggered = row.motor->sensorTriggered();
		if (row.lastSensorState && *row.lastSensorState == triggered)
			continue;
		row.lastSensorState = triggered;
		row.sensorIndicator->setStyleSheet(triggered ? kSensorIndicatorOnStyle
							      : kSensorIndicatorOffStyle);
	}
}

void CaptureWindow::onMotorSpeedChanged(int motorIndex, double speed) {
	if (motorIndex < 0 || motorIndex >= static_cast<int>(motorRows_.size()))
		return;
	if (QLabel *label = motorRows_[motorIndex].speedLabel)
		label->setText(QString("%1 sps").arg(speed, 0, 'f', 0));
}

void CaptureWindow::reportFault(FaultType type, MotorIndex motor) {
	bool expected = false;
	if (faultClaimed_.compare_exchange_strong(expected, true)) {
		std::lock_guard<std::mutex> lock(faultMutex_);
		firstFault_ = FaultInfo{type, motor};
	}
}

void CaptureWindow::recordSensorTriggerForShortFault(MotorIndex motor, long steps,
							 long shortThresholdSteps) {
	if (steps < shortThresholdSteps) {
		if (++shortsInARow_[motor] >= 10)
			reportFault(FaultType::MotorShortFault, motor);
	} else {
		shortsInARow_[motor] = 0;
	}
}

QString CaptureWindow::formatFaultMessage(const FaultInfo &fault) const {
	switch (fault.type) {
	case FaultType::MotorLongFault:
		return QString("FAULT: %1 - long fault (sensor not detected within "
				"faultTreshold steps).")
			.arg(kMotorNames[fault.motor]);
	case FaultType::MotorShortFault:
		return QString("FAULT: %1 - short fault (10 consecutive triggers under "
				"the short-fault threshold).")
			.arg(kMotorNames[fault.motor]);
	case FaultType::UploadBacklogFault:
		return QString("FAULT: upload backlog - %1 or more files pending in %2 "
				"for over 10 minutes.")
			.arg(kMaxPendingUploads)
			.arg(kShmCompleteDir);
	}
	return "FAULT: unknown.";
}

int CaptureWindow::countPendingUploads() {
	namespace fs = std::filesystem;
	std::error_code ec;
	int count = 0;
	for (const auto &entry : fs::directory_iterator(kShmCompleteDir, ec)) {
		if (entry.is_regular_file())
			++count;
	}
	return count;
}

void CaptureWindow::runSequenceLoop(std::optional<hqcore::GpioLine> sensorLearnLine) {
	using hqcore::MotionResult;

	hqcore::Motor &feeder = *motorRows_[MotorFeeder].motor;
	hqcore::Motor &filmdrive = *motorRows_[MotorFilmdrive].motor;
	hqcore::Motor &pickup = *motorRows_[MotorPickup].motor;
	const auto &fmt = *filmFormat_;
	const bool traceFilmdrive = qEnvironmentVariableIntValue("C_GUGUSSE_TRACE_FILMDRIVE") == 1;
	const hqcore::MotorDirection reelDirection = sequenceReelDirection_;
	bool problemStop = false; // true for any fault/error break (not gentle, not emergency)

	// Recalibrates feeder/pickup's peak "speed" cycle to cycle so the arm
	// sensor triggers right at targetTime - see core/SpeedAdapter.h. Local
	// to this run (not a CaptureWindow member): a fresh sequence starts
	// from the film format's configured speed every time, not wherever a
	// previous run's adaptation happened to land.
	hqcore::SpeedAdapter feederSpeedAdapter(fmt.feeder.speed, fmt.feeder.speed2,
						     feeder.config().minSpeed, feeder.config().maxSpeed,
						     fmt.feeder.targetTime);
	hqcore::SpeedAdapter pickupSpeedAdapter(fmt.pickup.speed, fmt.pickup.speed2,
						     pickup.config().minSpeed, pickup.config().maxSpeed,
						     fmt.pickup.targetTime);

	// White light stays on for the whole run (colour sensor - no per-channel
	// lighting); switched off again once the run ends, however it ends.
	if (light_)
		light_->set(LightController::Color::White);

	while (!gentleStopRequested_ && !emergencyStopRequested_) {
		// Backpressure: hold the next capture while /dev/shm/complete
		// has too many files still waiting for FTP to drain them -
		// otherwise a slow/unreachable server could let tmpfs usage
		// grow unbounded. If it never clears within 10 minutes
		// straight, that's a fault.
		{
			const auto waitStart = std::chrono::steady_clock::now();
			while (countPendingUploads() >= kMaxPendingUploads) {
				if (emergencyStopRequested_ || gentleStopRequested_)
					break;
				const double waited = std::chrono::duration<double>(
							       std::chrono::steady_clock::now() -
							       waitStart)
							       .count();
				if (waited > kUploadBacklogFaultSeconds) {
					reportFault(FaultType::UploadBacklogFault);
					break;
				}
				emit sequenceStatusChanged(
					QString("Holding: %1 files waiting for upload "
						"(limit %2)...")
						.arg(countPendingUploads())
						.arg(kMaxPendingUploads));
				std::this_thread::sleep_for(
					std::chrono::milliseconds(kUploadBacklogPollMs));
			}
		}
		if (emergencyStopRequested_) {
			emit sequenceStatusChanged("Emergency stop.");
			break;
		}
		if (faultClaimed_) {
			problemStop = true;
			emit sequenceStatusChanged(formatFaultMessage(*firstFault_));
			break;
		}
		if (gentleStopRequested_)
			break; // clean stop while holding for the upload backlog

		emit sequenceStatusChanged("A: capturing frame...");
		QString capturedName;
		bool captureOk = captureAndStage(&emergencyStopRequested_, capturedName);
		if (emergencyStopRequested_) {
			emit sequenceStatusChanged("Emergency stop.");
			break;
		}
		if (!captureOk) {
			emit sequenceStatusChanged("Capture/save failed - sequence stopped.");
			problemStop = true;
			break;
		}

		emit sequenceStatusChanged("B: feeder/pickup advancing to arm...");
		// Reflects the speed each motor is ABOUT to use this cycle in
		// its row's speed label (see MotorRow::speedLabel).
		emit motorSpeedChanged(MotorFeeder, feederSpeedAdapter.currentSpeed());
		emit motorSpeedChanged(MotorPickup, pickupSpeedAdapter.currentSpeed());
		hqcore::MotionOutcome feederOutcome;
		hqcore::MotionOutcome pickupOutcome;
		std::thread feederThread([&] {
			feederOutcome = feeder.moveTriangleUntilSensor(
				reelDirection, feederSpeedAdapter.currentSpeed(),
				feederSpeedAdapter.currentSpeed2(), fmt.feeder.targetTime,
				fmt.feeder.faultTreshold, emergencyStopRequested_);
		});
		std::thread pickupThread([&] {
			pickupOutcome = pickup.moveTriangleUntilSensor(
				reelDirection, pickupSpeedAdapter.currentSpeed(),
				pickupSpeedAdapter.currentSpeed2(), fmt.pickup.targetTime,
				fmt.pickup.faultTreshold, emergencyStopRequested_);
		});
		feederThread.join(); // C: join both threads
		pickupThread.join();

		if (emergencyStopRequested_) {
			emit sequenceStatusChanged("Emergency stop.");
			break;
		}

		// Long faults are immediate (per-call); short faults are a
		// rolling count across iterations - only fed by genuinely
		// successful triggers, not long-faults/aborts. Same for speed
		// recalibration: only a genuine sensor trigger is a
		// trustworthy timing sample.
		if (feederOutcome.result == MotionResult::LongFault)
			reportFault(FaultType::MotorLongFault, MotorFeeder);
		if (pickupOutcome.result == MotionResult::LongFault)
			reportFault(FaultType::MotorLongFault, MotorPickup);
		if (feederOutcome.result == MotionResult::Success) {
			recordSensorTriggerForShortFault(MotorFeeder, feederOutcome.steps,
							  fmt.feeder.ignoreInitial);
			if (feederOutcome.steps > 0)
				feederSpeedAdapter.recordCycleAndGetNextSpeed(feederOutcome.elapsedSeconds);
		}
		if (pickupOutcome.result == MotionResult::Success) {
			recordSensorTriggerForShortFault(MotorPickup, pickupOutcome.steps,
							  fmt.pickup.ignoreInitial);
			if (pickupOutcome.steps > 0)
				pickupSpeedAdapter.recordCycleAndGetNextSpeed(pickupOutcome.elapsedSeconds);
		}
		if (faultClaimed_) {
			problemStop = true;
			emit sequenceStatusChanged(formatFaultMessage(*firstFault_));
			break;
		}

		emit sequenceStatusChanged("D: filmdrive advancing fixed steps...");
		hqcore::SensorAdvanceTrace trace;
		auto *traceOutput = traceFilmdrive ? &trace : nullptr;
		// The detector samples film and holes while Learn is high, then
		// calculates its detection threshold when Learn goes low.
		if (sensorLearnLine)
			sensorLearnLine->set(1);
		const double startSpeed =
			std::min({filmdrive.config().minSpeed, fmt.filmdrive.speed, fmt.filmdrive.speed2});
		bool filmdriveOk = filmdrive.advanceFixedSteps(
			hqcore::MotorDirection::Cw, fmt.filmdrive.ignoreInitial, startSpeed,
			fmt.filmdrive.speed, fmt.filmdrive.speed2, emergencyStopRequested_, traceOutput);
		if (sensorLearnLine)
			sensorLearnLine->set(0);
		if (emergencyStopRequested_) {
			emit sequenceStatusChanged("Emergency stop.");
			break;
		}
		if (!filmdriveOk) {
			emit sequenceStatusChanged("Filmdrive advance aborted.");
			problemStop = true;
			break;
		}

		emit sequenceStatusChanged("E: filmdrive advancing to hole...");
		const long ignoreSensorSteps =
			fmt.filmdrive.sensorIgnoreInitial - fmt.filmdrive.ignoreInitial;
		auto holeOutcome = filmdrive.advanceUntilSensor(
			hqcore::MotorDirection::Cw, fmt.filmdrive.speed2,
			fmt.filmdrive.faultTreshold, emergencyStopRequested_, ignoreSensorSteps, traceOutput);
		if (traceOutput) {
			QStringList samples;
			for (std::size_t i = 0; i < trace.sampleCount; ++i) {
				const auto &sample = trace.samples[i];
				samples.append(QString("%1=%2").arg(sample.transitions).arg(sample.active ? 1 : 0));
			}
			qInfo().noquote() << "FILMDRIVE_TRACE" << capturedName
				<< "fixed=" << fmt.filmdrive.ignoreInitial
				<< "eligible=" << fmt.filmdrive.sensorIgnoreInitial
				<< "calibrated=" << bool(sensorLearnLine)
				<< "end=" << trace.transitions
				<< "result=" << static_cast<int>(holeOutcome.result)
				<< "sensor=" << samples.join(',') << (trace.truncated ? "(truncated)" : "");
		}
		if (emergencyStopRequested_) {
			emit sequenceStatusChanged("Emergency stop.");
			break;
		}
		if (holeOutcome.result == MotionResult::LongFault) {
			reportFault(FaultType::MotorLongFault, MotorFilmdrive);
		} else if (holeOutcome.result == MotionResult::Success) {
			recordSensorTriggerForShortFault(
				MotorFilmdrive, holeOutcome.steps - ignoreSensorSteps, kFilmdriveShortFaultSteps);
		}
		if (faultClaimed_) {
			problemStop = true;
			emit sequenceStatusChanged(formatFaultMessage(*firstFault_));
			break;
		}

		emit sequenceStatusChanged("F: settling...");
		std::this_thread::sleep_for(std::chrono::milliseconds(kSequenceSettleDelayMs));
		// G: loop back to A (checked at top of the while condition)
	}

	if (light_)
		light_->set(LightController::Color::Off);

	if (problemStop) {
		// Unlike Emergency Stop (which deliberately leaves motors
		// enabled), a genuine fault powers everything down.
		for (auto &row : motorRows_) {
			if (row.motor)
				row.motor->disable();
		}
	} else if (!emergencyStopRequested_) {
		emit sequenceStatusChanged("Sequence stopped.");
	}

	emit sequenceFinished();
}

void CaptureWindow::onSequenceButtonClicked() {
	if (sequenceRunning_) {
		gentleStopRequested_ = true;
		sequenceButton_->setEnabled(false);
		statusLabel_->setText("Finishing current iteration, then stopping...");
		return;
	}

	if (indexLookupPending_) {
		// Not ready to number frames yet: remember the request (or take it
		// back) instead of making the operator press again later.
		if (startWhenReady_)
			cancelStartWhenReady("Start cancelled.");
		else {
			startWhenReady_ = true;
			updateIndexUi();
		}
		return;
	}

	startSequence();
}

void CaptureWindow::startSequence() {
	if (sequenceRunning_ || indexLookupPending_)
		return;

	if (!filmFormat_ || !camera_ ||
	    !motorRows_[MotorFeeder].motor || !motorRows_[MotorFilmdrive].motor ||
	    !motorRows_[MotorPickup].motor) {
		QMessageBox::critical(this, "Cannot start",
				      "Camera, lights, motors, or film format settings "
				      "are unavailable.");
		return;
	}

	if (sequenceThread_.joinable())
		sequenceThread_.join();

	std::optional<hqcore::GpioLine> sensorLearnLine;
	if (filmFormat_->filmdrive.calibrateSensor) {
		const auto pin = motorRows_[MotorFilmdrive].motor->config().learnPin;
		const auto chip = hqcore::GpioLine::findHeaderChipPath();
		if (pin && chip)
			sensorLearnLine = hqcore::GpioLine::requestOutput(
				*chip, *pin, false, "gugusse-sensor-learn");
		if (!sensorLearnLine) {
			QMessageBox::critical(this, "Cannot start",
					      "Could not open the filmdrive sensor calibration pin.");
			return;
		}
	}

	gentleStopRequested_ = false;
	emergencyStopRequested_ = false;
	faultClaimed_ = false;
	firstFault_ = std::nullopt;
	shortsInARow_ = {};

	// Finish manual motion before the sequence takes over the STEP lines.
	for (auto &row : motorRows_)
		row.motor->stopJog();
	numpadJogActive_ = {};
	manualJogging_ = {};

	for (auto &row : motorRows_) {
		row.motor->enable();
		row.powerButton->setIcon(QIcon(kPowerOnIconPath));
	}

	captureFrameButton_->setEnabled(false);
	lightButton_->setEnabled(false);
	saveSettingsButton_->setEnabled(false);
	projectEdit_->setEnabled(false);
	filmFormatCombo_->setEnabled(false);
	reelDirectionCombo_->setEnabled(false);
	// Export mode/motor directions must not change under a running sequence.
	otherSettingsButton_->setEnabled(false);
	// Switching format restarts the camera - not while a run is in flight.
	// (The camera controls stay live: a frame is only ever kept once it
	// provably reflects the current settings, see HqCamera::captureStill.)
	captureFormatCombo_->setEnabled(false);
	// Motors/lights must stay reachable (Emergency Stop, motor power) for
	// the whole run - quitting mid-sequence would leave that unattended.
	quitButton_->setEnabled(false);
	for (auto &row : motorRows_) {
		row.leftJogButton->setEnabled(false);
		row.powerButton->setEnabled(false);
		row.rightJogButton->setEnabled(false);
	}

	sequenceRunning_ = true;
	whiteBalanceButton_->setEnabled(false);
	exposureMeasurement_.reset();
	cancelWhiteReferenceMeasurement();
	if (selectingWhiteReference_ || exposureSelection_)
		histogramWidget_->setSelecting(false);
	sequenceButton_->setText("Stop After This Frame");

	sequenceReelDirection_ = selectedReelDirection();
	sequenceThread_ = std::thread(&CaptureWindow::runSequenceLoop, this, std::move(sensorLearnLine));
}

void CaptureWindow::cancelStartWhenReady(const QString &why) {
	if (!startWhenReady_)
		return;
	startWhenReady_ = false;
	statusLabel_->setText(why);
	updateIndexUi();
}

// Keeps everything about the start-index check current: the "next frame"
// label, the Start button's text, and - while a sequence start is waiting
// for the check - a countdown in the status line.
void CaptureWindow::updateIndexUi() {
	if (!nextFrameLabel_)
		return;

	QString countdown;
	if (indexLookupPending_ && indexLookupTimeoutSec_ > 0) {
		const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
					     std::chrono::steady_clock::now() - indexLookupStart_)
					     .count();
		const int left = std::max<int>(0, indexLookupTimeoutSec_ - static_cast<int>(elapsed));
		countdown = QString("%1 s").arg(left);
	}

	if (indexLookupPending_) {
		nextFrameLabel_->setText(
			countdown.isEmpty()
				? QString("Next frame: checking...")
				: QString("Next frame: checking the FTP server... (%1 left)").arg(countdown));
	} else if (indexLookupFailed_) {
		nextFrameLabel_->setText(
			QString("Next frame: %1 (unverified!)").arg(frameCount_.load(), 5, 10, QChar('0')));
	} else {
		nextFrameLabel_->setText(
			QString("Next frame: %1").arg(frameCount_.load(), 5, 10, QChar('0')));
	}

	if (sequenceRunning_)
		return; // the sequence owns the button text and the status line

	if (!indexLookupPending_) {
		sequenceButton_->setText("Start Sequence");
		return;
	}

	if (startWhenReady_) {
		sequenceButton_->setText(countdown.isEmpty() ? QString("Cancel start")
							     : QString("Cancel start (%1)").arg(countdown));
		statusLabel_->setText(
			countdown.isEmpty()
				? QString("Checking the project directory for existing frames. The "
					  "sequence starts by itself as soon as the frame numbering is "
					  "known.")
				: QString("Waiting for the FTP server to answer (it may be waking up) - "
					  "giving up in %1. The sequence starts by itself as soon as "
					  "the frame numbering is known; press again to cancel.")
					  .arg(countdown));
	} else {
		sequenceButton_->setText("Start when ready");
	}
}

void CaptureWindow::onEmergencyStopClicked() {
	emergencyStopRequested_ = true;
	gentleStopRequested_ = true;
	statusLabel_->setText("EMERGENCY STOP requested...");
}

void CaptureWindow::onSequenceStatusChanged(QString text) {
	statusLabel_->setText(text);
}

void CaptureWindow::onSequenceFinished() {
	sequenceRunning_ = false;
	whiteBalanceButton_->setEnabled(true);
	focusIndicator_->reset(kFocusSettleMs);
	sequenceButton_->setText("Start Sequence");

	lightButton_->setEnabled(light_.has_value());
	// The sequence switched the light off when it ended.
	lightButton_->blockSignals(true);
	lightButton_->setChecked(false);
	lightButton_->blockSignals(false);
	saveSettingsButton_->setEnabled(true);
	projectEdit_->setEnabled(true);
	filmFormatCombo_->setEnabled(filmFormatCombo_->count() > 0);
	reelDirectionCombo_->setEnabled(true);
	otherSettingsButton_->setEnabled(true);
	captureFormatCombo_->setEnabled(true);
	quitButton_->setEnabled(true);
	for (auto &row : motorRows_) {
		if (!row.motor)
			continue;
		row.leftJogButton->setEnabled(true);
		row.powerButton->setEnabled(true);
		row.rightJogButton->setEnabled(true);
		// A fault disables motors outright (unlike a normal or
		// emergency stop, both of which leave them enabled) - resync
		// the power icon to whatever actually happened.
		row.powerButton->setIcon(row.motor->isEnabled() ? QIcon(kPowerOnIconPath)
								 : QIcon(kPowerOffIconPath));
	}

	// Any fault (a motor's arm/hole sensor never triggered or triggered
	// suspiciously early many times running, or the FTP upload backlog
	// never draining) is something going wrong most likely to be noticed
	// unattended - at the end of a roll, or an unreachable server - so
	// leaving the camera streaming with nobody watching is pointless. Stop it and hold both capture buttons
	// disabled until the fault dialog below is actually dismissed,
	// instead of re-enabling immediately like a normal or emergency stop
	// does.
	const bool faulted = faultClaimed_ && firstFault_.has_value();

	if (faulted) {
		stopCameraForFault();
	} else {
		captureFrameButton_->setEnabled(true);
		sequenceButton_->setEnabled(filmFormat_.has_value());
	}

	if (faulted) {
		QMessageBox::critical(this, "Sequence fault", formatFaultMessage(*firstFault_));
		resumeCameraAfterFaultAcknowledged();
	}
}

void CaptureWindow::onMotorPowerClicked(int index) {
	MotorRow &row = motorRows_[index];
	if (!row.motor)
		return;

	if (row.motor->isEnabled()) {
		row.motor->disable();
		numpadJogActive_[index] = false;
		manualJogging_[index] = false;
		row.powerButton->setIcon(QIcon(kPowerOffIconPath));
	} else {
		row.motor->enable();
		row.powerButton->setIcon(QIcon(kPowerOnIconPath));
	}
	focusIndicator_->reset(kFocusSettleMs);
}
