#pragma once

#include <QSettings>
#include <QUrl>
#include <QWidget>

#include <memory>
#include <vector>

class HeadlessLinkCapture;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

class LinkQueueWindow final : public QWidget {
	Q_OBJECT

public:
	explicit LinkQueueWindow(const QString &configDirectory);
	~LinkQueueWindow() override;

signals:
	void busyChanged(bool busy);

protected:
	void closeEvent(QCloseEvent *event) override;

private:
	struct Job {
		QUrl url;
		QString folder;
		QTreeWidgetItem *row = nullptr;
		HeadlessLinkCapture *capture = nullptr;
		bool finished = false;
		bool cancelled = false;
	};

	void addLinks();
	void startNext();
	void cancelSelected();
	void chooseFolder();
	void openFolder();
	void setMessage(const QString &message);

	QSettings settings;
	std::vector<std::unique_ptr<Job>> jobs;
	int running = 0;
	bool busy = false;

	QPlainTextEdit *input = nullptr;
	QLineEdit *folder = nullptr;
	QSpinBox *parallel = nullptr;
	QTreeWidget *list = nullptr;
	QLabel *message = nullptr;
	QPushButton *cancel = nullptr;
};
