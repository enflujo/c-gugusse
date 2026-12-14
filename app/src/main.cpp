#include <QApplication>
#include <QMessageBox>
#include <QScreen>
#include <QString>

#include "../core/AppPaths.h"
#include "CaptureWindow.h"

int main(int argc, char *argv[]) {
	QApplication app(argc, argv);
	app.setApplicationDisplayName("Gugusse EnFlujo");
	app.setApplicationVersion(C_GUGUSSE_VERSION);

	// First run (or a deleted file): create any missing config file in
	// ~/.config/c-gugusse from the installed defaults.
	const auto seeded = hqcore::seedConfigFiles();
	if (!seeded.error.empty()) {
		QMessageBox::warning(nullptr, "c-gugusse",
				     QString("Could not create the default configuration files:\n%1")
					     .arg(QString::fromStdString(seeded.error)));
	}

	CaptureWindow window;
	window.setWindowTitle(QStringLiteral("%1 %2").arg(app.applicationDisplayName(), app.applicationVersion()));
	window.resize(QSize(1200, 950).boundedTo(window.screen()->availableGeometry().size()));
	window.show();

	return app.exec();
}
