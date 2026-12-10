#pragma once

#include <QString>
#include <QVector>

struct SuBrowserWindow {
	quintptr handle;
	quint32 pid;
	QString title;
};

QVector<SuBrowserWindow> findSuBrowserWindows();
bool isSuBrowserWindow(quintptr handle, quint32 pid);
QString findSuBrowserExecutable();
