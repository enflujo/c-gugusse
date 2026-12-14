#include "OtherSettingsDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QPushButton>
#include <QString>
#include <QVBoxLayout>


#include "../core/FtpTest.h"

namespace {
constexpr int kModeFtp = 0;
constexpr int kModeLocal = 1;

// Same wording as ../GugusseRoller's MotorsAndFtpSetup.py: after "Test
// motor" the operator checks the physical direction against this and
// ticks "invert" if it is the wrong way round. (The test always
// commands "cw".)
struct MotorText {
	const char *invertLabel;
	const char *expected;
};
constexpr MotorText kMotorText[3] = {
	{"Feeder invert", "The feeder plateau should turn clockwise."},
	{"Main drive invert", "The skateboard wheel should turn counter-clockwise."},
	{"Pickup invert", "The pickup plateau should turn clockwise."},
};
constexpr const char *kMotorNames[3] = {"Feeder", "Filmdrive", "Pickup"};
} // namespace

OtherSettingsDialog::OtherSettingsDialog(const Values &initial,
					   std::array<bool, 3> motorAvailable,
					   MotorTestFn testMotor, QWidget *parent)
	: QDialog(parent), microstepping_(initial.microstepping), testMotor_(std::move(testMotor)) {
	setWindowTitle("Other settings");
	setModal(true);

	auto *layout = new QVBoxLayout(this);

	// --- Export ---
	auto *exportRow = new QHBoxLayout();
	exportRow->addWidget(new QLabel("Export mode:", this));
	modeCombo_ = new QComboBox(this);
	modeCombo_->addItem("FTP upload");
	modeCombo_->addItem("Local copy");
	modeCombo_->setToolTip(
		"Where finished frames go: uploaded to an FTP server, or moved to a\n"
		"directory on this machine (e.g. a USB drive). Either way they end up\n"
		"in a sub-directory named after the project.");
	exportRow->addWidget(modeCombo_);
	exportRow->addStretch(1);
	layout->addLayout(exportRow);

	ftpBox_ = new QGroupBox("FTP", this);
	auto *ftpForm = new QFormLayout(ftpBox_);
	serverEdit_ = new QLineEdit(QString::fromStdString(initial.ftp.server), ftpBox_);
	userEdit_ = new QLineEdit(QString::fromStdString(initial.ftp.user), ftpBox_);
	passwdEdit_ = new QLineEdit(QString::fromStdString(initial.ftp.passwd), ftpBox_);
	passwdEdit_->setEchoMode(QLineEdit::Password);
	auto *showPasswd = new QCheckBox("Show", ftpBox_);
	auto *passwdRow = new QHBoxLayout();
	passwdRow->addWidget(passwdEdit_, 1);
	passwdRow->addWidget(showPasswd);
	ftpPathEdit_ = new QLineEdit(QString::fromStdString(initial.ftp.path), ftpBox_);
	ftpPathEdit_->setToolTip("Directory on the server that the project directories are created in.");
	auto *testFtpButton = new QPushButton("Test FTP settings", ftpBox_);
	testFtpButton->setToolTip("Connects, creates a scratch directory, uploads a small file to\n"
				   "it and deletes both again.");
	ftpForm->addRow("Server address:", serverEdit_);
	ftpForm->addRow("Username:", userEdit_);
	ftpForm->addRow("Password:", passwdRow);
	ftpForm->addRow("Path:", ftpPathEdit_);
	ftpForm->addRow(testFtpButton);
	layout->addWidget(ftpBox_);

	localBox_ = new QGroupBox("Local copy", this);
	auto *localLayout = new QVBoxLayout(localBox_);
	auto *localRow = new QHBoxLayout();
	localPathEdit_ = new QLineEdit(QString::fromStdString(initial.exportSettings.localPath),
				       localBox_);
	auto *browseButton = new QPushButton("Browse...", localBox_);
	localRow->addWidget(new QLabel("Save path:", localBox_));
	localRow->addWidget(localPathEdit_, 1);
	localRow->addWidget(browseButton);
	localLayout->addLayout(localRow);
	auto *localHint = new QLabel("Frames are moved to <save path>/<project name>/. The save "
				     "path itself must already exist (mounted).",
				     localBox_);
	localHint->setWordWrap(true);
	localLayout->addWidget(localHint);
	layout->addWidget(localBox_);

	// --- Motors ---
	auto *motorsBox = new QGroupBox("Motor direction", this);
	auto *motorsLayout = new QVBoxLayout(motorsBox);
	for (int i = 0; i < 3; ++i) {
		auto *row = new QHBoxLayout();
		motorTestButtons_[i] = new QPushButton("Test motor", motorsBox);
		invertChecks_[i] = new QCheckBox(kMotorText[i].invertLabel, motorsBox);
		invertChecks_[i]->setChecked(initial.invert[i]);
		invertChecks_[i]->setToolTip(kMotorText[i].expected);
		motorTestButtons_[i]->setToolTip(
			QString("Turns the motor a short way \"clockwise\". %1\nIf it turned the "
				"wrong way, tick the invert box.")
				.arg(kMotorText[i].expected));
		row->addWidget(motorTestButtons_[i]);
		row->addWidget(invertChecks_[i]);
		calibrationButtons_[i] = new QPushButton(motorsBox);
		updateCalibrationButton(i);
		row->addWidget(calibrationButtons_[i]);
		row->addStretch(1);
		motorsLayout->addLayout(row);
		if (!motorAvailable[i]) {
			motorTestButtons_[i]->setEnabled(false);
			invertChecks_[i]->setEnabled(false);
			calibrationButtons_[i]->setEnabled(false);
			motorTestButtons_[i]->setToolTip("Motor unavailable (see hardwarecfg.json).");
		}
		connect(motorTestButtons_[i], &QPushButton::clicked, this,
			[this, i] { onTestMotorClicked(i); });
		connect(calibrationButtons_[i], &QPushButton::clicked, this,
			[this, i] { onCalibrateMotorClicked(i); });
	}
	layout->addWidget(motorsBox);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
	layout->addWidget(buttons);

	modeCombo_->setCurrentIndex(initial.exportSettings.mode ==
						     hqcore::ExportSettings::Mode::Local
					     ? kModeLocal
					     : kModeFtp);
	onModeChanged();
	initialExport_ = values().exportSettings;
	initialFtp_ = currentFtp();

	connect(modeCombo_, &QComboBox::currentIndexChanged, this,
		&OtherSettingsDialog::onModeChanged);
	connect(showPasswd, &QCheckBox::toggled, this, [this](bool show) {
		passwdEdit_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
	});
	connect(browseButton, &QPushButton::clicked, this, &OtherSettingsDialog::onBrowseClicked);
	connect(testFtpButton, &QPushButton::clicked, this, &OtherSettingsDialog::onTestFtpClicked);
	connect(buttons, &QDialogButtonBox::accepted, this, &OtherSettingsDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, this, &OtherSettingsDialog::reject);
}

OtherSettingsDialog::~OtherSettingsDialog() {
	if (ftpTestThread_.joinable())
		ftpTestThread_.join();
}

void OtherSettingsDialog::onModeChanged() {
	const bool ftp = modeCombo_->currentIndex() == kModeFtp;
	ftpBox_->setEnabled(ftp);
	localBox_->setEnabled(!ftp);
}

void OtherSettingsDialog::onBrowseClicked() {
	QString start = localPathEdit_->text();
	if (!QFileInfo(start).isDir())
		start = "/media";
	const QString chosen = QFileDialog::getExistingDirectory(
		this, "Choose the save directory", start, QFileDialog::ShowDirsOnly);
	if (!chosen.isEmpty()) // empty = cancelled
		localPathEdit_->setText(chosen);
}

hqcore::FtpConfig OtherSettingsDialog::currentFtp() const {
	hqcore::FtpConfig cfg;
	cfg.server = serverEdit_->text().trimmed().toStdString();
	cfg.user = userEdit_->text().toStdString();
	cfg.passwd = passwdEdit_->text().toStdString();
	cfg.path = ftpPathEdit_->text().toStdString();
	return cfg;
}

OtherSettingsDialog::Values OtherSettingsDialog::values() const {
	Values v;
	v.exportSettings.mode = modeCombo_->currentIndex() == kModeLocal
					? hqcore::ExportSettings::Mode::Local
					: hqcore::ExportSettings::Mode::Ftp;
	v.exportSettings.localPath = localPathEdit_->text().trimmed().toStdString();
	v.ftp = currentFtp();
	v.microstepping = microstepping_;
	for (int i = 0; i < 3; ++i)
		v.invert[i] = invertChecks_[i]->isChecked();
	return v;
}

void OtherSettingsDialog::setBusy(bool busy) {
	busy_ = busy;
	setEnabled(!busy);
}

void OtherSettingsDialog::done(int result) {
	if (busy_)
		return;
	QDialog::done(result);
}

void OtherSettingsDialog::accept() {
	if (busy_)
		return;
	const Values v = values();
	if (v.exportSettings == initialExport_ && v.ftp == initialFtp_) {
		QDialog::accept();
		return;
	}

	// Only the chosen export mode has to be usable - the other one's
	// fields are kept as typed either way.
	if (v.exportSettings.mode == hqcore::ExportSettings::Mode::Ftp) {
		if (v.ftp.server.empty()) {
			QMessageBox::warning(this, "FTP server missing",
					     "Enter the FTP server address, or switch the export "
					     "mode to Local copy.");
			return;
		}
	} else {
		if (v.exportSettings.localPath.empty()) {
			QMessageBox::warning(this, "Save path missing",
					     "Choose the directory to copy the frames to.");
			return;
		}
		if (!QFileInfo(QString::fromStdString(v.exportSettings.localPath)).isDir()) {
			const auto choice = QMessageBox::question(
				this, "Save path not found",
				QString("\"%1\" doesn't exist right now (drive not mounted?). "
					"Frames can't be copied until it does.\n\nSave anyway?")
					.arg(QString::fromStdString(v.exportSettings.localPath)),
				QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
			if (choice != QMessageBox::Yes)
				return;
		}
	}
	QDialog::accept();
}

void OtherSettingsDialog::onTestFtpClicked() {
	if (busy_)
		return;
	const hqcore::FtpConfig cfg = currentFtp();
	if (cfg.server.empty()) {
		QMessageBox::warning(this, "FTP server missing", "Enter the FTP server address first.");
		return;
	}

	if (ftpTestThread_.joinable())
		ftpTestThread_.join();
	setBusy(true);
	ftpTestThread_ = std::thread([this, cfg] {
		const QString error = QString::fromStdString(hqcore::testFtpConnection(cfg));
		QMetaObject::invokeMethod(
			this,
			[this, error] {
				setBusy(false);
				if (error.isEmpty())
					QMessageBox::information(this, "SUCCESS", "It seems to work.");
				else
					QMessageBox::critical(this, "FTP test failed", error);
			},
			Qt::QueuedConnection);
	});
}

void OtherSettingsDialog::onTestMotorClicked(int motor) {
	if (busy_ || !testMotor_)
		return;
	setBusy(true);
	testMotor_(motor, invertChecks_[motor]->isChecked(), false, [this, motor](bool ok) {
		setBusy(false);
		if (ok)
			QMessageBox::information(this, "Motor test", kMotorText[motor].expected);
		else
			QMessageBox::warning(this, "Motor test", "The motor test could not complete.");
	});
}

void OtherSettingsDialog::updateCalibrationButton(int motor) {
	const auto value = microstepping_[motor];
	calibrationButtons_[motor]->setText(value.measured
		? QString("Calibrate (1/%1)").arg(value.measured) : QString("Calibrate…"));
}

void OtherSettingsDialog::onCalibrateMotorClicked(int motor) {
	if (busy_ || !testMotor_)
		return;
	const auto title = QString("Calibrate %1").arg(kMotorNames[motor]);
	QMessageBox confirm(QMessageBox::Information, title,
		"Remove the film and reel. Mark the motor shaft and watch how far the mark turns.",
		QMessageBox::Cancel, this);
	auto *start = confirm.addButton("Start test", QMessageBox::AcceptRole);
	confirm.setDefaultButton(QMessageBox::Cancel);
	confirm.exec();
	if (confirm.clickedButton() != start)
		return;

	setBusy(true);
	testMotor_(motor, invertChecks_[motor]->isChecked(), true, [this, motor, title](bool ok) {
		setBusy(false);
		if (!ok) {
			QMessageBox::warning(this, title, "The test could not complete. Repeat the measurement.");
			return;
		}
		QDialog result(this);
		result.setWindowTitle(title);
		auto *form = new QFormLayout(&result);
		auto *rotation = new QComboBox(&result);
		// With 1600 rising edges and a 200-step motor, turns = 8 / division.
		rotation->addItem("Choose what you saw", 0);
		rotation->addItem("One full turn", 8);
		rotation->addItem("Half a turn", 16);
		rotation->addItem("A quarter turn", -1);
		rotation->addItem("Two full turns", 4);
		rotation->addItem("Four full turns", 2);
		rotation->addItem("Did not move / another amount", -2);
		form->addRow("How far did the mark turn?", rotation);
		auto *hint = new QLabel(&result);
		hint->setWordWrap(true);
		form->addRow(hint);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &result);
		buttons->button(QDialogButtonBox::Ok)->setText("Use result");
		form->addRow(buttons);
		const auto update = [&] {
			const int measured = rotation->currentData().toInt();
			if (measured > 0)
				hint->setText(QString("Driver setting: 1/%1 step").arg(measured));
			else if (measured == -1)
				hint->setText("Check that you marked the shaft of a 1.8° motor. A quarter turn cannot be identified in this test.");
			else if (measured == -2)
				hint->setText("No driver setting identified. Check that the motor can turn freely and repeat the test.");
			else
				hint->clear();
			buttons->button(QDialogButtonBox::Ok)->setEnabled(measured > 0);
		};
		connect(rotation, &QComboBox::currentIndexChanged, &result, update);
		connect(buttons, &QDialogButtonBox::accepted, &result, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, &result, &QDialog::reject);
		update();
		if (result.exec() == QDialog::Accepted) {
			const int measured = rotation->currentData().toInt();
			const int baseline = microstepping_[motor].reference;
			microstepping_[motor] = {measured, baseline ? baseline : measured};
			updateCalibrationButton(motor);
		}
	});
}
