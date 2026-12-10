#include "BrowserRecordingServer.hpp"
#include "LinkQueueWindow.hpp"
#include "RecorderWindow.hpp"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QLockFile>
#include <QMessageBox>
#include <QMutex>
#include <QPainter>
#include <QStandardPaths>

#include <cstdio>
#include <util/base.h>

namespace {
struct LogFile {
	QFile file;
	QMutex mutex;
};

void writeLog(int level, const char *format, va_list args, void *parameter)
{
	auto &log = *static_cast<LogFile *>(parameter);
	char message[4096];
	vsnprintf(message, sizeof(message), format, args);
	const QByteArray time = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")).toUtf8();
	const QMutexLocker lock(&log.mutex);
	log.file.write(time + " [" + QByteArray::number(level) + "] " + message + '\n');
	log.file.flush();
}

QIcon appIcon()
{
	QPixmap pixmap(64, 64);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(Qt::NoPen);
	painter.setBrush(QColor(32, 37, 49));
	painter.drawRoundedRect(QRectF(2, 2, 60, 60), 15, 15);
	painter.setBrush(QColor(250, 105, 112));
	painter.drawEllipse(QRectF(20, 20, 24, 24));
	return QIcon(pixmap);
}
} // namespace

int main(int argc, char **argv)
{
	QApplication application(argc, argv);
	QCoreApplication::setApplicationName(QStringLiteral("수클론"));
	QApplication::setApplicationDisplayName(QStringLiteral("수클론"));
	application.setWindowIcon(appIcon());
	QDir::setCurrent(QCoreApplication::applicationDirPath());

	const QString config = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
	const bool browserServer = application.arguments().contains(QStringLiteral("--browser-capture-server"));
	if (config.isEmpty() || !QDir().mkpath(config)) {
		if (!browserServer)
			QMessageBox::critical(nullptr, QStringLiteral("수클론"),
					      QStringLiteral("앱 설정 폴더를 열 수 없습니다."));
		return 1;
	}
	QLockFile appLock(QDir(config).filePath(QStringLiteral("recorder.lock")));
	if (!appLock.tryLock(0)) {
		BrowserRecordingServer::notifyExisting(!browserServer);
		return 0;
	}
	QSettings integration(QStringLiteral("HKEY_CURRENT_USER\\Software\\SuClone"), QSettings::NativeFormat);
	integration.setValue(QStringLiteral("ExecutablePath"), QDir::toNativeSeparators(application.applicationFilePath()));
	integration.sync();

	LogFile log;
	log.file.setFileName(QDir(config).filePath(QStringLiteral("수클론.log")));
	const bool logging = log.file.open(QIODevice::WriteOnly | QIODevice::Truncate);
	if (logging)
		base_set_log_handler(writeLog, &log);

	int result = 1;
	{
		RecorderWindow window(config);
		LinkQueueWindow links(config);
		QObject::connect(&window, &RecorderWindow::linkRecorderRequested, &links, [&links] {
			links.showNormal();
			links.raise();
			links.activateWindow();
		});
		QObject::connect(&links, &LinkQueueWindow::busyChanged, &application,
				 [&application, &window, &links](bool busy) {
					 application.setQuitOnLastWindowClosed(!busy);
					 if (!busy && !window.isVisible() && !links.isVisible() &&
					     window.browserRecordingState(0) == QStringLiteral("idle"))
						 application.quit();
				 });
		BrowserRecordingServer server(window);
		QString error;
		if (window.initialize(&error, !browserServer) && server.open()) {
			if (!browserServer)
				window.showRecorder();
			result = application.exec();
		} else if (!browserServer) {
			if (error.isEmpty())
				error = QStringLiteral("수브라우저 녹화 연결을 열 수 없습니다.");
			QMessageBox::critical(nullptr, QStringLiteral("수클론을 열 수 없습니다"), error);
		}
	}
	if (logging)
		base_set_log_handler(nullptr, nullptr);
	return result;
}
