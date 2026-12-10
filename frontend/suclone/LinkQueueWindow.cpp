#include "LinkQueueWindow.hpp"
#include "HeadlessLinkCapture.hpp"
#include "SuBrowser.hpp"

#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTreeWidget>
#include <QVBoxLayout>

LinkQueueWindow::LinkQueueWindow(const QString &configDirectory)
	: settings(QDir(configDirectory).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat)
{
	setWindowTitle(QStringLiteral("수클론 · 링크 녹화"));
	setMinimumSize(700, 490);
	resize(850, 620);
	setStyleSheet(QStringLiteral(R"qss(
QWidget { background: #151821; color: #eef1f7; font-family: "Malgun Gothic","Segoe UI"; font-size: 13px; }
QLabel { background: transparent; }
QLabel#heading { font-size: 23px; font-weight: bold; }
QLabel#message { color: #bac6db; }
QTreeWidget,QPlainTextEdit,QLineEdit,QSpinBox,QPushButton {
  background: #242b39; border: 1px solid #45516a; border-radius: 6px; padding: 5px;
}
QTreeWidget::item { min-height: 27px; }
QTreeWidget::item:selected { background: #415372; }
QHeaderView::section { background: #242b39; border: none; padding: 6px; }
QPushButton { padding: 7px 11px; }
QPushButton:hover { background: #35445e; }
QPushButton:disabled { color: #8d9ab0; }
QPushButton#start { background: #f6656e; color: #19131a; font-weight: bold; }
QPushButton#start:hover { background: #ff8690; }
)qss"));

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(20, 16, 20, 16);
	layout->setSpacing(10);
	auto *title = new QLabel(QStringLiteral("링크 녹화"), this);
	title->setObjectName(QStringLiteral("heading"));
	layout->addWidget(title);

	input = new QPlainTextEdit(this);
	input->setAccessibleName(QStringLiteral("녹화할 주소 목록"));
	input->setPlaceholderText(QStringLiteral("녹화할 영상 주소를 한 줄에 하나씩 붙여넣으세요."));
	input->setMaximumHeight(113);
	layout->addWidget(input);

	auto *controls = new QHBoxLayout();
	auto *parallelLabel = new QLabel(QStringLiteral("동시 녹화"), this);
	parallel = new QSpinBox(this);
	parallel->setRange(1, 4);
	parallel->setValue(settings.value(QStringLiteral("links/parallel"), 3).toInt());
	parallelLabel->setBuddy(parallel);
	auto *start = new QPushButton(QStringLiteral("녹화 목록에 추가"), this);
	start->setObjectName(QStringLiteral("start"));
	controls->addWidget(parallelLabel);
	controls->addWidget(parallel);
	controls->addStretch();
	controls->addWidget(start);
	layout->addLayout(controls);

	auto *location = new QHBoxLayout();
	auto *locationLabel = new QLabel(QStringLiteral("저장 위치"), this);
	folder = new QLineEdit(this);
	folder->setReadOnly(true);
	folder->setAccessibleName(QStringLiteral("링크 녹화 저장 위치"));
	const QString videos = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
	const QString defaultFolder = QDir(videos).filePath(QStringLiteral("수클론"));
	folder->setText(settings.value(QStringLiteral("links/folder"),
				       settings.value(QStringLiteral("folder"), defaultFolder)).toString());
	auto *change = new QPushButton(QStringLiteral("변경"), this);
	auto *open = new QPushButton(QStringLiteral("열기"), this);
	location->addWidget(locationLabel);
	location->addWidget(folder, 1);
	location->addWidget(change);
	location->addWidget(open);
	layout->addLayout(location);

	list = new QTreeWidget(this);
	list->setHeaderLabels({QStringLiteral("주소"), QStringLiteral("상태"), QStringLiteral("저장 파일")});
	list->setRootIsDecorated(false);
	list->setUniformRowHeights(true);
	list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	list->header()->setSectionResizeMode(2, QHeaderView::Stretch);
	layout->addWidget(list, 1);

	auto *footer = new QHBoxLayout();
	message = new QLabel(this);
	message->setObjectName(QStringLiteral("message"));
	message->setWordWrap(true);
	cancel = new QPushButton(QStringLiteral("선택 항목 취소"), this);
	cancel->setEnabled(false);
	footer->addWidget(message, 1);
	footer->addWidget(cancel);
	layout->addLayout(footer);

	connect(start, &QPushButton::clicked, this, &LinkQueueWindow::addLinks);
	connect(change, &QPushButton::clicked, this, &LinkQueueWindow::chooseFolder);
	connect(open, &QPushButton::clicked, this, &LinkQueueWindow::openFolder);
	connect(cancel, &QPushButton::clicked, this, &LinkQueueWindow::cancelSelected);
	connect(parallel, &QSpinBox::valueChanged, this, [this](int value) {
		settings.setValue(QStringLiteral("links/parallel"), value);
		startNext();
	});
	connect(list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
		for (const auto &job : jobs) {
			if (job->row == item) {
				cancel->setEnabled(!job->finished && !job->cancelled);
				return;
			}
		}
		cancel->setEnabled(false);
	});
	connect(list, &QTreeWidget::itemDoubleClicked, this, [](QTreeWidgetItem *item, int) {
		const QString path = item->data(2, Qt::UserRole).toString();
		if (QFileInfo(path).isFile())
			QDesktopServices::openUrl(QUrl::fromLocalFile(path));
	});
}

LinkQueueWindow::~LinkQueueWindow()
{
	for (const auto &job : jobs) {
		if (job->capture) {
			job->capture->disconnect(this);
			delete job->capture;
		}
	}
}

void LinkQueueWindow::addLinks()
{
	const QString output = folder->text();
	if (output.isEmpty() || !QDir().mkpath(output)) {
		setMessage(QStringLiteral("저장 폴더를 만들 수 없습니다."));
		return;
	}
	if (findSuBrowserExecutable().isEmpty()) {
		setMessage(QStringLiteral("수브라우저 실행 파일을 찾을 수 없습니다. 수허브에서 수브라우저를 설치하세요."));
		return;
	}

	QSet<QUrl> pending;
	for (const auto &job : jobs)
		if (!job->finished && !job->cancelled)
			pending.insert(job->url);

	QStringList remaining;
	int added = 0;
	for (const QString &line : input->toPlainText().split(QLatin1Char('\n'))) {
		const QString value = line.trimmed();
		if (value.isEmpty())
			continue;
		const QUrl url(value, QUrl::StrictMode);
		if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
		    (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
			remaining.append(value);
			continue;
		}
		if (pending.contains(url))
			continue;
		pending.insert(url);
		auto job = std::make_unique<Job>();
		job->url = url;
		job->folder = output;
		job->row = new QTreeWidgetItem(list, {url.toDisplayString(QUrl::RemoveQuery | QUrl::RemoveFragment),
						     QStringLiteral("대기"), QString()});
		jobs.push_back(std::move(job));
		++added;
	}
	input->setPlainText(remaining.join(QLatin1Char('\n')));
	if (!remaining.isEmpty())
		setMessage(QStringLiteral("%1개 주소를 확인해 주세요. http 또는 https 주소를 한 줄에 하나씩 입력합니다.")
				   .arg(remaining.size()));
	else if (added)
		setMessage(QStringLiteral("%1개를 녹화 목록에 추가했습니다.").arg(added));
	else
		setMessage(QStringLiteral("추가할 새 주소가 없습니다."));
	startNext();
}

void LinkQueueWindow::startNext()
{
	for (const auto &entry : jobs) {
		if (running >= parallel->value())
			break;
		auto *job = entry.get();
		if (job->finished || job->cancelled || job->capture)
			continue;
		const QString browser = findSuBrowserExecutable();
		if (browser.isEmpty()) {
			job->finished = true;
			job->row->setText(1, QStringLiteral("실패"));
			job->row->setText(2, QStringLiteral("수브라우저 실행 파일을 찾을 수 없습니다."));
			continue;
		}
		++running;
		job->row->setText(1, QStringLiteral("준비 중"));
		job->capture = new HeadlessLinkCapture(this);
		connect(job->capture, &HeadlessLinkCapture::progress, this, [job](const QString &state) {
			if (!job->cancelled)
				job->row->setText(1, state);
		});
		connect(job->capture, &HeadlessLinkCapture::finished, this, [this, job](const QString &path, const QString &error) {
			--running;
			job->finished = true;
			job->capture->deleteLater();
			job->capture = nullptr;
			if (job->cancelled) {
				job->row->setText(1, QStringLiteral("취소"));
			} else if (error.isEmpty() && QFileInfo(path).isFile()) {
				job->row->setText(1, QStringLiteral("완료"));
				job->row->setText(2, QFileInfo(path).fileName());
				job->row->setToolTip(2, QDir::toNativeSeparators(path));
				job->row->setData(2, Qt::UserRole, path);
			} else {
				job->row->setText(1, QStringLiteral("실패"));
				const QString reason = error.isEmpty() ? QStringLiteral("저장 파일을 찾을 수 없습니다.") : error;
				job->row->setText(2, reason);
				job->row->setToolTip(2, reason);
			}
			if (list->currentItem() == job->row)
				cancel->setEnabled(false);
			startNext();
		}, Qt::QueuedConnection);
		job->capture->start(browser, job->url, job->folder);
	}
	const bool nextBusy = running != 0;
	if (nextBusy != busy) {
		busy = nextBusy;
		emit busyChanged(busy);
	}
}

void LinkQueueWindow::cancelSelected()
{
	for (const auto &job : jobs) {
		if (job->row != list->currentItem() || job->finished || job->cancelled)
			continue;
		job->cancelled = true;
		job->row->setText(1, job->capture ? QStringLiteral("취소 중") : QStringLiteral("취소"));
		cancel->setEnabled(false);
		if (job->capture)
			job->capture->cancel();
		else
			startNext();
		return;
	}
}

void LinkQueueWindow::chooseFolder()
{
	const QString choice = QFileDialog::getExistingDirectory(this, QStringLiteral("링크 녹화 저장 위치"), folder->text());
	if (!choice.isEmpty()) {
		folder->setText(choice);
		settings.setValue(QStringLiteral("links/folder"), choice);
	}
}

void LinkQueueWindow::openFolder()
{
	const QString path = folder->text();
	if (path.isEmpty() || !QDir().mkpath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
		setMessage(QStringLiteral("저장 폴더를 열 수 없습니다."));
}

void LinkQueueWindow::setMessage(const QString &text)
{
	message->setText(text);
}

void LinkQueueWindow::closeEvent(QCloseEvent *event)
{
	if (busy) {
		hide();
		event->ignore();
	} else {
		event->accept();
	}
}
