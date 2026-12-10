#include "SuBrowser.hpp"

#include <QDir>
#include <QFileInfo>
#include <QVarLengthArray>

#include <windows.h>
#include <winver.h>

#include <iterator>

namespace {
const auto localDefault = QStringLiteral("C:/ai/chromium/src/out/Default/chrome.exe");

bool isSuBrowserFile(const QString &file)
{
	const QFileInfo executable(file);
	if (!executable.isFile() || executable.fileName().compare(QStringLiteral("chrome.exe"), Qt::CaseInsensitive) != 0)
		return false;
	if (executable.canonicalFilePath().compare(localDefault, Qt::CaseInsensitive) == 0)
		return true;

	const auto *path = reinterpret_cast<LPCWSTR>(file.utf16());
	const DWORD size = GetFileVersionInfoSizeW(path, nullptr);
	if (!size || size > 1024 * 1024)
		return false;
	QByteArray data(int(size), Qt::Uninitialized);
	if (!GetFileVersionInfoW(path, 0, size, data.data()))
		return false;

	void *table = nullptr;
	UINT tableSize = 0;
	if (!VerQueryValueW(data.constData(), L"\\VarFileInfo\\Translation", &table, &tableSize))
		return false;
	struct Translation {
		WORD language;
		WORD codePage;
	};
	const auto *translations = static_cast<const Translation *>(table);
	for (UINT i = 0; i < tableSize / sizeof(Translation); ++i) {
		wchar_t key[64];
		swprintf_s(key, std::size(key), L"\\StringFileInfo\\%04x%04x\\ProductName", translations[i].language,
			   translations[i].codePage);
		void *value = nullptr;
		UINT length = 0;
		if (VerQueryValueW(data.constData(), key, &value, &length) && length > 1 &&
		    QString::fromWCharArray(static_cast<const wchar_t *>(value), length - 1)
				    .compare(QStringLiteral("SuBrowser"), Qt::CaseInsensitive) == 0)
			return true;
	}
	return false;
}

QString executableForPid(DWORD pid)
{
	const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!process)
		return {};
	QVarLengthArray<wchar_t, 1024> path(32768);
	DWORD length = DWORD(path.size());
	const bool found = QueryFullProcessImageNameW(process, 0, path.data(), &length);
	CloseHandle(process);
	return found ? QString::fromWCharArray(path.constData(), int(length)) : QString();
}

DWORD windowOwner(HWND hwnd)
{
	if (!IsWindow(hwnd) || !IsWindowVisible(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd)
		return 0;
	if (GetWindow(hwnd, GW_OWNER) || (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
		return 0;
	wchar_t windowClass[80];
	if (!GetClassNameW(hwnd, windowClass, int(std::size(windowClass))) ||
	    QString::fromWCharArray(windowClass) != QStringLiteral("Chrome_WidgetWin_1"))
		return 0;
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	return pid;
}

BOOL CALLBACK collectWindow(HWND hwnd, LPARAM opaque)
{
	const DWORD pid = windowOwner(hwnd);
	if (!pid || !isSuBrowserFile(executableForPid(pid)))
		return TRUE;
	wchar_t name[768];
	const int length = GetWindowTextW(hwnd, name, int(std::size(name)));
	if (length > 0) {
		auto &windows = *reinterpret_cast<QVector<SuBrowserWindow> *>(opaque);
		windows.push_back({reinterpret_cast<quintptr>(hwnd), quint32(pid), QString::fromWCharArray(name, length)});
	}
	return TRUE;
}
} // namespace

QVector<SuBrowserWindow> findSuBrowserWindows()
{
	QVector<SuBrowserWindow> windows;
	EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&windows));
	return windows;
}

bool isSuBrowserWindow(quintptr handle, quint32 pid)
{
	return pid && windowOwner(reinterpret_cast<HWND>(handle)) == pid && isSuBrowserFile(executableForPid(pid));
}

QString findSuBrowserExecutable()
{
	const auto running = findSuBrowserWindows();
	if (!running.isEmpty()) {
		const QString current = executableForPid(running.front().pid);
		if (isSuBrowserFile(current))
			return current;
	}
	const QString appData = qEnvironmentVariable("APPDATA");
	const QString installed = QDir(appData).filePath(QStringLiteral("SuHub/apps/subrowser/app/chrome.exe"));
	for (const auto &candidate : {installed, QStringLiteral("C:/ai/chromium/src/out/Release/chrome.exe"), localDefault})
		if (isSuBrowserFile(candidate))
			return QFileInfo(candidate).absoluteFilePath();
	return {};
}
