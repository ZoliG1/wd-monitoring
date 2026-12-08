/*
Recording Renamer for OBS Studio
Copyright (C) 2026 ZoliG1

After a recording stops, asks for a name and puts it in front of the file name:
     - PS4 - 19.11.2026 19-48-55.mp4
  -> Johnny hack - PS4 - 19.11.2026 19-48-55.mp4

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.
*/

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <plugin-support.h>
#include "obs-websocket-api.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCompleter>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QSet>
#include <QStringListModel>
#include <QUrl>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QPointer>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>
#include <string>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Asks for a name when a recording stops and puts it in front of the file name.";
}

namespace {

const char *DOCK_ID = "recording-renamer-scripts-dock";

struct Settings {
	bool master = true;  /* "Enable WD monitoring": off = whole plugin off */
	bool enabled = true;
	bool useTimeout = true;
	int timeout = 20;
	bool useMonitor = true; /* fill in the name detected by the Watch Dogs monitor */
	/* words that end the player's name when it is passed to the monitor */
	QString tagWords = QStringLiteral("hack, invader, tailing, camper, glitcher, permajam, evade, escape, permahack, noob, ragequit");
	bool autoStart = false; /* start recording when someone invades you */
	bool autoSearch = false; /* start recording when someone finds you in search (deleted if they skip) */
	bool autoStop = false;  /* stop recording when that invasion ends */
};

Settings g_settings;
QPointer<QCheckBox> g_dockCheck;
QPointer<QCheckBox> g_dockAutoStart;
QPointer<QCheckBox> g_dockAutoSearch;
QPointer<QCheckBox> g_dockAutoStop;
QPointer<QCheckBox> g_dockMonitor;
QPointer<QPushButton> g_dockDisconnect;
QPointer<QLabel> g_dockStatus;
QPointer<QWidget> g_dockInner; /* everything in the dock, grayed out when WD monitoring is off */
QPointer<QLineEdit> g_activeEdit; /* name box of the rename window that is open now */
obs_websocket_vendor g_vendor = nullptr;
double g_recordingStart = 0; /* Unix seconds, 0 = unknown */

/* ------------------------------------------------------------ settings file */

std::string settingsPath()
{
	char *p = obs_module_config_path("settings.json");
	std::string s = p ? p : "";
	bfree(p);
	return s;
}

void loadSettings()
{
	obs_data_t *d = obs_data_create_from_json_file_safe(settingsPath().c_str(), "bak");
	if (!d)
		return;
	obs_data_set_default_bool(d, "enabled", true);
	obs_data_set_default_bool(d, "master_enabled", true);
	obs_data_set_default_bool(d, "use_timeout", true);
	obs_data_set_default_int(d, "timeout", 20);
	obs_data_set_default_bool(d, "use_monitor", true);
	obs_data_set_default_string(d, "tag_words", "hack, invader, tailing, camper, glitcher, permajam, evade, escape, permahack, noob, ragequit");
	obs_data_set_default_bool(d, "auto_start", false);
	obs_data_set_default_bool(d, "auto_stop", false);
	g_settings.enabled = obs_data_get_bool(d, "enabled");
	g_settings.master = obs_data_get_bool(d, "master_enabled");
	g_settings.useTimeout = obs_data_get_bool(d, "use_timeout");
	g_settings.timeout = (int)obs_data_get_int(d, "timeout");
	g_settings.useMonitor = obs_data_get_bool(d, "use_monitor");
	g_settings.tagWords = QString::fromUtf8(obs_data_get_string(d, "tag_words"));
	g_settings.autoStart = obs_data_get_bool(d, "auto_start");
	g_settings.autoSearch = obs_data_get_bool(d, "auto_search");
	g_settings.autoStop = obs_data_get_bool(d, "auto_stop");
	if (g_settings.timeout < 1)
		g_settings.timeout = 20;
	obs_data_release(d);
}

void saveSettings()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "enabled", g_settings.enabled);
	obs_data_set_bool(d, "master_enabled", g_settings.master);
	obs_data_set_bool(d, "use_timeout", g_settings.useTimeout);
	obs_data_set_int(d, "timeout", g_settings.timeout);
	obs_data_set_bool(d, "use_monitor", g_settings.useMonitor);
	obs_data_set_string(d, "tag_words", g_settings.tagWords.toUtf8().constData());
	obs_data_set_bool(d, "auto_start", g_settings.autoStart);
	obs_data_set_bool(d, "auto_search", g_settings.autoSearch);
	obs_data_set_bool(d, "auto_stop", g_settings.autoStop);
	obs_data_save_json_safe(d, settingsPath().c_str(), "tmp", "bak");
	obs_data_release(d);
}

/* ------------------------------------------------------------ remembered names
 * names.txt: one word per line, plain UTF-8 text, editable in Notepad. */

QString namesPath()
{
	char *p = obs_module_config_path("names.txt");
	const QString s = QString::fromUtf8(p ? p : "");
	bfree(p);
	return s;
}

void ensureNamesFile()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	const QString path = namesPath();
	if (!path.isEmpty() && !QFileInfo::exists(path)) {
		QFile f(path);
		if (f.open(QIODevice::WriteOnly))
			f.close(); /* starts empty */
	}
}

QStringList loadNames()
{
	QFile f(namesPath());
	if (!f.open(QIODevice::ReadOnly))
		return {};
	const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
	QStringList out;
	QSet<QString> seen;
	for (const QString &line : lines) {
		const QString w = line.trimmed();
		if (w.isEmpty() || seen.contains(w.toLower()))
			continue;
		seen.insert(w.toLower());
		out << w;
	}
	out.sort(Qt::CaseInsensitive);
	return out;
}

/* Adds every word of a saved name to names.txt (skipping ones already there). */
void rememberNames(const QString &name)
{
	QSet<QString> known;
	for (const QString &w : loadNames())
		known.insert(w.toLower());

	QStringList add;
	for (const QString &w : name.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
		if (!known.contains(w.toLower())) {
			known.insert(w.toLower());
			add << w;
		}
	}
	if (add.isEmpty())
		return;

	ensureNamesFile();
	QFile f(namesPath());
	if (!f.open(QIODevice::Append)) {
		obs_log(LOG_WARNING, "Could not write names.txt");
		return;
	}
	for (const QString &w : add)
		f.write((w + QStringLiteral("\r\n")).toUtf8());
}

/* ------------------------------------------------------------ Watch Dogs monitor
 * wd_monitor.py writes %USERPROFILE%\wd_monitor\wd_sessions.txt, one session per
 * line: "start<TAB>end<TAB>label" (Unix seconds, end 0 while still running). */

QString monitorSessionsPath()
{
	return QDir::homePath() + QStringLiteral("/wd_monitor/wd_sessions.txt");
}

double nowSeconds()
{
	return double(QDateTime::currentMSecsSinceEpoch()) / 1000.0;
}

/* Label of the last session that overlapped the recording, or "" if none.
 * sessionId (optional) gets that session's id (its start time as written). */
QString detectedLabel(double recStart, double recEnd, QString *sessionId = nullptr)
{
	if (!g_settings.useMonitor)
		return {};
	QFile f(monitorSessionsPath());
	if (!f.open(QIODevice::ReadOnly))
		return {};
	const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
	if (recStart <= 0)
		recStart = recEnd - 3600; /* start unknown: look at the last hour */

	double bestStart = -1;
	QString best;
	for (const QString &line : lines) {
		const QStringList parts = line.trimmed().split(QLatin1Char('\t'));
		if (parts.size() != 3)
			continue;
		bool ok1 = false, ok2 = false;
		const double start = parts[0].toDouble(&ok1);
		const double end = parts[1].toDouble(&ok2);
		if (!ok1 || !ok2)
			continue;
		const bool overlaps = start <= recEnd && (end <= 0 || end >= recStart);
		if (overlaps && start >= bestStart) {
			bestStart = start;
			best = parts[2].trimmed();
			if (sessionId)
				*sessionId = parts[0].trimmed();
		}
	}
	return best;
}

/* "Name by WDmon" only matters while Recording Renamer is on: otherwise it is
 * shown unchecked and grayed out (its saved setting is kept for later). */
void updateDockMonitorBox()
{
	if (!g_dockMonitor)
		return;
	QSignalBlocker block(g_dockMonitor);
	g_dockMonitor->setEnabled(g_settings.enabled);
	g_dockMonitor->setChecked(g_settings.enabled && g_settings.useMonitor);
}

/* "Enable WD monitoring": off turns the whole plugin off and grays out the dock;
 * every other setting is kept and comes back when it is turned on again. */
void setMaster(bool on)
{
	g_settings.master = on;
	saveSettings();
	if (g_dockInner)
		g_dockInner->setEnabled(on);
	obs_log(LOG_INFO, "WD monitoring %s", on ? "enabled" : "disabled");
}

void setEnabled(bool on)
{
	g_settings.enabled = on;
	saveSettings();
	if (g_dockCheck && g_dockCheck->isChecked() != on) {
		QSignalBlocker block(g_dockCheck);
		g_dockCheck->setChecked(on);
	}
	updateDockMonitorBox();
	obs_log(LOG_INFO, "Recording Renamer %s", on ? "enabled" : "disabled");
}

/* Changes one on/off setting, saves it and updates its dock checkbox. */
void setFlag(bool &flag, QCheckBox *dockBox, bool on, const char *what)
{
	flag = on;
	saveSettings();
	if (dockBox && dockBox->isChecked() != on) {
		QSignalBlocker block(dockBox);
		dockBox->setChecked(on);
	}
	obs_log(LOG_INFO, "%s %s", what, on ? "on" : "off");
}

QWidget *mainWindow()
{
	return static_cast<QWidget *>(obs_frontend_get_main_window());
}

/* ------------------------------------------------------------ renaming */

QString cleanName(const QString &text)
{
	static const QString invalid = QStringLiteral("<>:\"/\\|?*");
	QString out;
	for (const QChar c : text) {
		if (c.unicode() >= 32 && !invalid.contains(c))
			out += c;
	}
	out = out.trimmed();
	while (out.endsWith(QLatin1Char('.')) || out.endsWith(QLatin1Char(' ')))
		out.chop(1);
	return out;
}

QString uniqueTarget(const QFileInfo &fi, const QString &prefix)
{
	const QDir dir = fi.absoluteDir();
	const QString base = prefix + fi.completeBaseName();
	const QString ext = fi.suffix().isEmpty() ? QString() : QStringLiteral(".") + fi.suffix();

	QString target = dir.filePath(base + ext);
	for (int n = 2; QFileInfo::exists(target); n++)
		target = dir.filePath(QStringLiteral("%1 (%2)%3").arg(base).arg(n).arg(ext));
	return target;
}

/* The file can still be locked for a moment after recording stops, so retry
 * for up to ~20 seconds without blocking the OBS window. */
void renameWithRetry(const QString &from, const QString &to, int attempt)
{
	if (QFile::rename(from, to)) {
		obs_log(LOG_INFO, "Renamed recording to '%s'", to.toUtf8().constData());
		return;
	}
	if (attempt >= 40) {
		obs_log(LOG_WARNING, "Could not rename '%s'", from.toUtf8().constData());
		QMessageBox::warning(mainWindow(), QStringLiteral("Recording Renamer"),
				     QStringLiteral("Could not rename\n%1\n\nto\n%2\n\nThe file may be in use.")
					     .arg(QFileInfo(from).fileName(), QFileInfo(to).fileName()));
		return;
	}
	QTimer::singleShot(500, [from, to, attempt]() { renameWithRetry(from, to, attempt + 1); });
}

/* Moves the recording to the Recycle Bin, retrying while the file is locked. */
void trashWithRetry(const QString &path, int attempt)
{
	if (!QFileInfo::exists(path) || QFile::moveToTrash(path)) {
		obs_log(LOG_INFO, "Moved recording to the Recycle Bin: '%s'", path.toUtf8().constData());
		return;
	}
	if (attempt >= 40) {
		obs_log(LOG_WARNING, "Could not delete '%s'", path.toUtf8().constData());
		QMessageBox::warning(mainWindow(), QStringLiteral("Recording Renamer"),
				     QStringLiteral("Could not move\n%1\nto the Recycle Bin.\n\nThe file may be in use.")
					     .arg(QFileInfo(path).fileName()));
		return;
	}
	QTimer::singleShot(500, [path, attempt]() { trashWithRetry(path, attempt + 1); });
}

/* Endings the Watch Dogs monitor puts after the player's name. Words added
 * with Stream Deck buttons go between the name and this ending:
 * "john invader" + camper + runner -> "john camper runner invader". */
bool isRoleWord(const QString &w)
{
	const QString l = w.toLower();
	return l == QStringLiteral("hack") || l == QStringLiteral("invader") || l == QStringLiteral("tailing");
}

/* How many words at the end of the name form the ending (0, 1 or 2).
 * The first word (the player's name) is never counted as ending. */
int roleSuffixWords(const QStringList &words)
{
	const int n = int(words.size());
	if (n >= 3 && words[n - 2].compare(QStringLiteral("tailing"), Qt::CaseInsensitive) == 0 &&
	    (words[n - 1].compare(QStringLiteral("invader"), Qt::CaseInsensitive) == 0 ||
	     words[n - 1].compare(QStringLiteral("hack"), Qt::CaseInsensitive) == 0))
		return 2;
	if (n >= 2 && isRoleWord(words[n - 1]))
		return 1;
	return 0;
}

/* Tells the Watch Dogs monitor which player name you saved for one of its
 * sessions (first word of the name), so it can remember it for that player's
 * IP (used for the Xbox, where names can't be read from the traffic).
 * One line per save in %USERPROFILE%\wd_monitor\obs_names.txt. */
QStringList g_addedWords; /* words added with Stream Deck buttons in the open rename window */

/* The player's name = the words before the first word that is not part of a
 * name: hack / invader / tailing, the words in settings ("camper", "noob" ...)
 * and anything added with a Stream Deck button. Xbox names can have spaces:
 * "Vengo en Paz950 camper invader" -> "Vengo en Paz950". */
QString playerNameFrom(const QString &savedName)
{
	QSet<QString> tags;
	for (const QString &t : g_settings.tagWords.split(QRegularExpression(QStringLiteral("[,;\\s]+")),
							  Qt::SkipEmptyParts))
		tags.insert(t.toLower());
	for (const QString &t : g_addedWords)
		for (const QString &w : t.split(QLatin1Char(' '), Qt::SkipEmptyParts))
			tags.insert(w.toLower());
	QStringList name;
	for (const QString &w : savedName.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
		if (isRoleWord(w) || tags.contains(w.toLower()))
			break;
		name << w;
	}
	return name.join(QLatin1Char(' '));
}

/* Line format: session id <TAB> player name [<TAB> player info [<TAB> marks]].
 * marks = comma-separated list of: cheater, watchout, skilled.
 * The session id is empty when the monitor detected nothing for this
 * recording; the monitor then keeps the info under the player's name only. */
void tellMonitorName(const QString &sessionId, const QString &savedName, QString info, const QStringList &marks)
{
	const QString player = playerNameFrom(savedName);
	info = info.simplified(); /* no tabs or line breaks */
	const bool hasName = !player.isEmpty() && player.compare(QStringLiteral("Unknown"), Qt::CaseInsensitive) != 0;
	if (info.isEmpty() && marks.isEmpty() && (sessionId.isEmpty() || !hasName))
		return;
	const QString dir = QDir::homePath() + QStringLiteral("/wd_monitor");
	QDir().mkpath(dir);
	QFile f(dir + QStringLiteral("/obs_names.txt"));
	if (!f.open(QIODevice::Append))
		return;
	QString line = sessionId + QLatin1Char('\t') + player;
	if (!info.isEmpty() || !marks.isEmpty())
		line += QLatin1Char('\t') + info;
	if (!marks.isEmpty())
		line += QLatin1Char('\t') + marks.join(QLatin1Char(','));
	f.write((line + QLatin1Char('\n')).toUtf8());
	obs_log(LOG_INFO, "Told the monitor: session %s = %s%s%s%s", sessionId.toUtf8().constData(),
		player.toUtf8().constData(),
		marks.isEmpty() ? "" : (QStringLiteral(" (") + marks.join(QStringLiteral(", ")) + QLatin1Char(')')).toUtf8().constData(),
		info.isEmpty() ? "" : ", info: ",
		info.toUtf8().constData());
}

/* Removes the last added word. With an ending ("john camper invader") that is
 * the word just before the ending; otherwise the last word. */
void removeLastWord(QLineEdit *edit)
{
	QStringList words = edit->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
	if (!words.isEmpty()) {
		const int suffix = roleSuffixWords(words);
		if (suffix > 0 && words.size() > suffix + 1)
			words.removeAt(words.size() - suffix - 1);
		else
			words.removeLast();
	}
	const QString text = words.join(QLatin1Char(' '));
	edit->setText(text);
	edit->setCursorPosition(int(text.size()));
	edit->setFocus();
}

/* Red U-turn "undo" arrow, drawn in code so it needs no image files. */
QIcon undoIcon()
{
	QPixmap pm(64, 64);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	const QColor red(0xE5, 0x48, 0x4D);

	QPainterPath path;
	path.moveTo(20, 20);
	path.lineTo(40, 20);
	path.arcTo(QRectF(28, 20, 24, 24), 90, -180); /* round the right side */
	path.lineTo(16, 44);
	p.setPen(QPen(red, 7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPath(path);

	QPainterPath head; /* arrow head pointing left */
	head.moveTo(4, 20);
	head.lineTo(22, 7);
	head.lineTo(22, 33);
	head.closeSubpath();
	p.setPen(QPen(red, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.setBrush(red);
	p.drawPath(head);
	p.end();
	return QIcon(pm);
}

/* ------------------------------------------------------------ rename dialog */

void showRenameDialog(const QString &path, bool allowTimeout = true, double recStart = 0, double recEnd = 0)
{
	const QFileInfo fi(path);
	if (!fi.exists()) {
		obs_log(LOG_WARNING, "Recording not found: '%s'", path.toUtf8().constData());
		return;
	}

	auto *dlg = new QDialog(mainWindow(), Qt::Dialog | Qt::WindowTitleHint | Qt::WindowCloseButtonHint |
						      Qt::WindowStaysOnTopHint);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setWindowTitle(QStringLiteral("Name this recording"));
	dlg->setProperty("recordingPath", fi.absoluteFilePath());
	dlg->setMinimumWidth(580);

	auto *title = new QLabel(QStringLiteral("Type a name (it goes in front of the file name):"));
	auto *edit = new QLineEdit;
	g_activeEdit = edit;
	g_addedWords.clear();

	/* Suggestions from names.txt for the word being typed. */
	auto *completer = new QCompleter(new QStringListModel(loadNames(), dlg), dlg);
	completer->setCaseSensitivity(Qt::CaseInsensitive);
	completer->setModelSorting(QCompleter::CaseInsensitivelySortedModel);
	completer->setFilterMode(Qt::MatchStartsWith);
	completer->setCompletionMode(QCompleter::PopupCompletion);
	completer->setMaxVisibleItems(8);
	completer->setWidget(edit);

	QObject::connect(edit, &QLineEdit::textEdited, dlg, [=]() {
		const QString before = edit->text().left(edit->cursorPosition());
		const QString word = before.mid(before.lastIndexOf(QLatin1Char(' ')) + 1);
		if (word.isEmpty()) {
			completer->popup()->hide();
			return;
		}
		completer->setCompletionPrefix(word);
		const int count = completer->completionCount();
		if (count == 0 || (count == 1 && completer->currentCompletion() == word)) {
			completer->popup()->hide();
			return;
		}
		completer->complete();
	});
	QObject::connect(completer, QOverload<const QString &>::of(&QCompleter::activated), dlg,
			 [=](const QString &choice) {
				 const QString text = edit->text();
				 const int pos = edit->cursorPosition();
				 const int start = int(text.left(pos).lastIndexOf(QLatin1Char(' '))) + 1;
				 edit->setText(text.left(start) + choice + text.mid(pos));
				 edit->setCursorPosition(start + int(choice.size()));
			 });
	auto *preview = new QLabel;
	preview->setWordWrap(true);
	auto *status = new QLabel;
	auto *detected = new QLabel;
	detected->setVisible(false);
	{ /* a bit smaller and light grey: a hint, not the main text */
		QFont f = detected->font();
		f.setPointSizeF(f.pointSizeF() > 0 ? f.pointSizeF() * 0.88 : 8.0);
		detected->setFont(f);
		detected->setStyleSheet(QStringLiteral("color: #a9adb3;"));
	}

	/* Notes about the player, kept by the Watch Dogs monitor and shown when
	 * you meet them again. */
	auto *line = new QFrame;
	line->setFrameShape(QFrame::NoFrame);
	line->setFixedHeight(2);
	line->setStyleSheet(QStringLiteral("background: rgba(255, 255, 255, 0.18);"));
	auto *infoTitle = new QLabel(QStringLiteral("Player info:"));
	auto *info = new QLineEdit;
	info->setToolTip(QStringLiteral("Saved by wd_monitor with the player's name and IP, and shown when you "
					"hack them or they invade you again"));
	auto *cheater = new QCheckBox(QStringLiteral("Cheater"));
	cheater->setToolTip(QStringLiteral("wd_monitor marks this player as a cheater and plays cheater_alert.mp3 "
					   "when you meet them again"));
	auto *watchOut = new QCheckBox(QStringLiteral("Watch out"));
	watchOut->setToolTip(QStringLiteral("wd_monitor shows a yellow WATCH OUT label next to this player's name (no sound)"));
	auto *skilled = new QCheckBox(QStringLiteral("Skilled"));
	skilled->setToolTip(QStringLiteral("wd_monitor shows a green SKILLED label next to this player's name (no sound)"));
	auto *marksRow = new QHBoxLayout;
	marksRow->setSpacing(18);
	marksRow->addWidget(cheater);
	marksRow->addWidget(watchOut);
	marksRow->addWidget(skilled);
	marksRow->addStretch(1);
	auto marksList = [=]() {
		QStringList m;
		if (cheater->isChecked())
			m << QStringLiteral("cheater");
		if (watchOut->isChecked())
			m << QStringLiteral("watchout");
		if (skilled->isChecked())
			m << QStringLiteral("skilled");
		return m;
	};

	auto *buttons = new QDialogButtonBox;
	QPushButton *save = buttons->addButton(QStringLiteral("Save"), QDialogButtonBox::AcceptRole);
	buttons->addButton(QStringLiteral("Skip"), QDialogButtonBox::RejectRole);
	save->setDefault(true);

	auto *del = new QPushButton(QStringLiteral("Delete"));
	del->setAutoDefault(false);
	del->setToolTip(QStringLiteral("Move this recording to the Recycle Bin"));

	auto *undo = new QPushButton;
	undo->setIcon(undoIcon());
	undo->setIconSize(QSize(28, 28));
	undo->setAutoDefault(false);
	undo->setFlat(true);
	undo->setCursor(Qt::PointingHandCursor);
	undo->setStyleSheet(QStringLiteral("QPushButton { border: none; background: transparent; padding: 2px 6px; }"
					   "QPushButton:hover { background: rgba(255, 255, 255, 0.08); border-radius: 4px; }"
					   "QPushButton:pressed { background: rgba(255, 255, 255, 0.15); }"));
	undo->setToolTip(QStringLiteral("Remove the last word"));

	auto *bottom = new QHBoxLayout;
	bottom->addWidget(del);
	bottom->addStretch(1);
	bottom->addWidget(undo);
	bottom->addSpacing(14);
	bottom->addWidget(buttons);

	auto *layout = new QVBoxLayout(dlg);
	layout->addWidget(title);
	layout->addWidget(edit);
	layout->addWidget(detected);
	layout->addWidget(preview);
	layout->addSpacing(4);
	layout->addWidget(line);
	layout->addSpacing(4);
	layout->addWidget(infoTitle);
	layout->addWidget(info);
	layout->addLayout(marksRow);
	layout->addWidget(status);
	layout->addSpacing(8);
	layout->addLayout(bottom);

	/* Tab: name -> player info -> Cheater -> Watch out -> Skilled -> Save -> Skip -> Delete */
	QWidget::setTabOrder(edit, info);
	QWidget::setTabOrder(info, cheater);
	QWidget::setTabOrder(cheater, watchOut);
	QWidget::setTabOrder(watchOut, skilled);
	QWidget::setTabOrder(skilled, save);

	const bool useTimeout = allowTimeout && g_settings.useTimeout && g_settings.timeout > 0;
	auto remaining = std::make_shared<int>(g_settings.timeout);
	auto autoSetting = std::make_shared<bool>(false); /* text is being filled in by the monitor */
	auto userTouched = std::make_shared<bool>(false); /* user (or Stream Deck) changed the text */
	auto autoText = std::make_shared<QString>();
	auto autoId = std::make_shared<QString>(); /* monitor session the text came from */
	if (recEnd <= 0)
		recEnd = nowSeconds();
	auto *timer = new QTimer(dlg);
	timer->setInterval(1000);

	auto updateStatus = [=]() {
		if (!useTimeout)
			status->setText(QStringLiteral("Enter = save   Esc = keep original name"));
		else if (timer->isActive() && !autoText->isEmpty() && !*userTouched)
			status->setText(QStringLiteral("Saving the detected name in %1 s - start typing to change it")
						.arg(*remaining));
		else if (timer->isActive())
			status->setText(
				QStringLiteral("Closing in %1 s - start typing to keep this open").arg(*remaining));
		else
			status->setText(QStringLiteral("Countdown paused - Enter = save, Esc = skip"));
	};
	auto updatePreview = [=]() {
		const QString name = cleanName(edit->text());
		if (name.isEmpty())
			preview->setText(QStringLiteral("Keeps:  %1").arg(fi.fileName()));
		else
			preview->setText(QStringLiteral("New name:  %1%2").arg(name, fi.fileName()));
	};

	QObject::connect(timer, &QTimer::timeout, dlg, [=]() {
		if (--*remaining <= 0) {
			timer->stop();
			if (!*userTouched && !cleanName(edit->text()).isEmpty())
				dlg->accept(); /* untouched detected name: save it */
			else
				dlg->reject();
		} else {
			updateStatus();
		}
	});
	QObject::connect(edit, &QLineEdit::textChanged, dlg, [=](const QString &text) {
		if (!*autoSetting) {
			*userTouched = true;
			if (!text.isEmpty() && timer->isActive())
				timer->stop();
		}
		updatePreview();
		updateStatus();
	});
	QObject::connect(info, &QLineEdit::textChanged, dlg, [=](const QString &text) {
		if (!text.isEmpty() && timer->isActive()) {
			timer->stop();
			updateStatus();
		}
	});
	for (QCheckBox *box : {cheater, watchOut, skilled}) {
		QObject::connect(box, &QCheckBox::toggled, dlg, [=]() {
			if (timer->isActive()) {
				timer->stop();
				updateStatus();
			}
		});
	}
	QObject::connect(undo, &QPushButton::clicked, dlg, [=]() { removeLastWord(edit); });
	QObject::connect(del, &QPushButton::clicked, dlg, [=]() {
		timer->stop();
		updateStatus();
		const auto answer = QMessageBox::question(
			dlg, QStringLiteral("Delete recording"),
			QStringLiteral("Move this recording to the Recycle Bin?\n\n%1").arg(fi.fileName()),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (answer != QMessageBox::Yes)
			return;
		trashWithRetry(fi.absoluteFilePath(), 0);
		dlg->reject(); /* reject = no rename */
	});
	QObject::connect(buttons, &QDialogButtonBox::accepted, dlg, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
	QObject::connect(dlg, &QDialog::accepted, [=]() {
		const QString name = cleanName(edit->text());
		if (name.isEmpty()) {
			/* file keeps its name, but the player info is still kept */
			if (!info->text().trimmed().isEmpty() || !marksList().isEmpty())
				tellMonitorName(*autoId, *autoText, info->text(), marksList());
			return;
		}
		rememberNames(name);
		tellMonitorName(*autoId, name, info->text(), marksList());
		renameWithRetry(fi.absoluteFilePath(), uniqueTarget(fi, name), 0);
	});

	/* Name detected by the Watch Dogs monitor. It can still change for a few
	 * seconds (the invader's name often arrives late), so keep checking while
	 * the window is open, as long as the user hasn't changed the text. */
	auto applyDetected = [=]() {
		if (*userTouched)
			return;
		QString id;
		const QString label = cleanName(detectedLabel(recStart, recEnd, &id));
		if (label.isEmpty() || label == *autoText)
			return;
		*autoText = label;
		*autoId = id;
		*autoSetting = true;
		edit->setText(label);
		edit->setCursorPosition(int(label.size()));
		*autoSetting = false;
		detected->setText(QStringLiteral("Detected by the Watch Dogs monitor: %1").arg(label));
		detected->setVisible(true);
		updateStatus();
	};
	applyDetected();
	if (g_settings.useMonitor) {
		auto *poll = new QTimer(dlg);
		poll->setInterval(1000);
		QObject::connect(poll, &QTimer::timeout, dlg, applyDetected);
		poll->start();
	}

	if (useTimeout)
		timer->start();
	updatePreview();
	updateStatus();

	dlg->show();
	dlg->raise();
	dlg->activateWindow();
	edit->setFocus();
}

void showDialogForLastRecording(bool allowTimeout)
{
	char *p = obs_frontend_get_last_recording();
	if (!p || !*p) {
		bfree(p);
		QMessageBox::information(mainWindow(), QStringLiteral("Recording Renamer"),
					 QStringLiteral("There is no recording from this OBS session yet."));
		return;
	}
	const QString path = QString::fromUtf8(p);
	bfree(p);
	showRenameDialog(path, allowTimeout);
}

/* ------------------------------------------------------------ add word (Stream Deck) */

/* Appends a word after what is already typed, with a single space between. */
bool addWordToActiveDialog(const QString &rawWord)
{
	if (!g_activeEdit)
		return false;
	const QString word = cleanName(rawWord);
	if (word.isEmpty())
		return true;
	g_addedWords << word;

	/* Insert before the ending (hack / invader / tailing ...) if there is one;
	 * a button that adds an ending word itself still goes at the end. */
	QStringList words = g_activeEdit->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
	const QStringList add = word.split(QLatin1Char(' '), Qt::SkipEmptyParts);
	const int suffix = isRoleWord(add.first()) ? 0 : roleSuffixWords(words);
	const int at = int(words.size()) - suffix;
	for (int i = 0; i < add.size(); ++i)
		words.insert(at + i, add[i]);
	const QString text = words.join(QLatin1Char(' '));

	g_activeEdit->setText(text); /* also pauses the countdown */
	g_activeEdit->setCursorPosition(int(text.size()));
	if (QWidget *w = g_activeEdit->window()) {
		w->raise();
		w->activateWindow();
	}
	g_activeEdit->setFocus();
	return true;
}

struct AddWordTask {
	std::string word;
	bool ok = false;
};

/* obs-websocket request "add_word" {"word": "invader"} -> {"ok": true/false}
 * Runs on the websocket thread, so the work is handed to the OBS UI thread. */
void onAddWordRequest(obs_data_t *request, obs_data_t *response, void *)
{
	const char *w = obs_data_get_string(request, "word");
	AddWordTask task;
	task.word = w ? w : "";

	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *t = static_cast<AddWordTask *>(param);
			t->ok = addWordToActiveDialog(QString::fromUtf8(t->word.c_str()));
		},
		&task, true);

	obs_data_set_bool(response, "ok", task.ok);
	if (!task.ok)
		obs_data_set_string(response, "error", "No rename window is open");
}

/* obs-websocket request "remove_word" {} -> {"ok": true/false} */
void onRemoveWordRequest(obs_data_t *, obs_data_t *response, void *)
{
	bool ok = false;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *result = static_cast<bool *>(param);
			*result = false;
			if (!g_activeEdit)
				return;
			removeLastWord(g_activeEdit);
			if (QWidget *w = g_activeEdit->window()) {
				w->raise();
				w->activateWindow();
			}
			*result = true;
		},
		&ok, true);

	obs_data_set_bool(response, "ok", ok);
	if (!ok)
		obs_data_set_string(response, "error", "No rename window is open");
}

/* obs-websocket request "delete_recording" {} -> {"ok": true/false}
 * Moves the recording shown in the open rename window to the Recycle Bin
 * without asking. Does nothing while a recording is running. */
struct DeleteTask {
	bool ok = false;
	const char *error = "";
};

void onDeleteRequest(obs_data_t *, obs_data_t *response, void *)
{
	DeleteTask task;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *t = static_cast<DeleteTask *>(param);
			if (obs_frontend_recording_active()) {
				t->error = "Recording is still running";
				return;
			}
			if (!g_activeEdit) {
				t->error = "No rename window is open";
				return;
			}
			auto *dlg = qobject_cast<QDialog *>(g_activeEdit->window());
			const QString path = dlg ? dlg->property("recordingPath").toString() : QString();
			if (path.isEmpty()) {
				t->error = "No recording to delete";
				return;
			}
			trashWithRetry(path, 0);
			dlg->reject(); /* close the window, no rename */
			t->ok = true;
		},
		&task, true);

	obs_data_set_bool(response, "ok", task.ok);
	if (!task.ok)
		obs_data_set_string(response, "error", task.error);
}

/* obs-websocket request "save" {} -> {"ok": true/false}
 * Same as clicking Save in the rename window. */
void onSaveRequest(obs_data_t *, obs_data_t *response, void *)
{
	bool ok = false;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *result = static_cast<bool *>(param);
			*result = false;
			if (!g_activeEdit)
				return;
			if (auto *dlg = qobject_cast<QDialog *>(g_activeEdit->window())) {
				dlg->accept();
				*result = true;
			}
		},
		&ok, true);

	obs_data_set_bool(response, "ok", ok);
	if (!ok)
		obs_data_set_string(response, "error", "No rename window is open");
}

/* ------------------------------------------------------------ auto record
 * Watches wd_sessions.txt once a second. A new running session whose label
 * ends in "invader" (any kind: hacking, tailing, friend list, retaliation)
 * starts the recording; when that session gets an end time the recording
 * stops. Skips never create a session, so they never record. */

struct MonitorSession {
	QString id;
	double start = 0;
	double end = 0;
	QString label;
};

QList<MonitorSession> readMonitorSessions()
{
	QList<MonitorSession> out;
	QFile f(monitorSessionsPath());
	if (!f.open(QIODevice::ReadOnly))
		return out;
	for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
		const QStringList parts = line.trimmed().split(QLatin1Char('\t'));
		if (parts.size() != 3)
			continue;
		bool ok1 = false, ok2 = false;
		MonitorSession m;
		m.id = parts[0];
		m.start = parts[0].toDouble(&ok1);
		m.end = parts[1].toDouble(&ok2);
		m.label = parts[2].trimmed();
		if (ok1 && ok2)
			out << m;
	}
	return out;
}

bool isInvasion(const MonitorSession &m)
{
	/* "name invader", "name invader (hack)", "name invader (tailing)" */
	return m.label.contains(QStringLiteral(" invader"), Qt::CaseInsensitive);
}

QSet<QString> g_seenSessions;   /* sessions already handled (or there before OBS started) */
QString g_recordingFor;         /* session the current recording is following, "" = none */
bool g_autoStarted = false;     /* this recording was started by us */
bool g_watcherPrimed = false;
QSet<QString> g_endedSessions;  /* invasions we saw end (a reconnect re-opens them) */

/* ------------------------------------------------------------ disconnect
 * The dock button (or Stream Deck) leaves "disconnect" in command.txt; the
 * monitor turns the PS4's switch port off for a few seconds and answers in
 * command_result.txt ("time<TAB>ok|error<TAB>text"). */

double g_disconnectAsked = 0;

void setDockStatus(const QString &text, bool error = false)
{
	if (!g_dockStatus)
		return;
	g_dockStatus->setText(text);
	g_dockStatus->setStyleSheet(error ? QStringLiteral("color: #E8A74A;") : QString());
	g_dockStatus->setVisible(!text.isEmpty());
}

bool requestDisconnect()
{
	if (!g_settings.master)
		return false;
	const QString dir = QDir::homePath() + QStringLiteral("/wd_monitor");
	QDir().mkpath(dir);
	QFile f(dir + QStringLiteral("/command.txt"));
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		setDockStatus(QStringLiteral("Could not write command.txt"), true);
		return false;
	}
	f.write("disconnect\n");
	f.close();
	g_disconnectAsked = nowSeconds();
	setDockStatus(QStringLiteral("Disconnecting..."));
	if (g_dockDisconnect)
		g_dockDisconnect->setEnabled(false);
	obs_log(LOG_INFO, "Disconnect requested");
	return true;
}

void checkDisconnectResult()
{
	if (g_disconnectAsked <= 0)
		return;
	QFile f(QDir::homePath() + QStringLiteral("/wd_monitor/command_result.txt"));
	if (f.open(QIODevice::ReadOnly)) {
		const QStringList parts = QString::fromUtf8(f.readAll()).trimmed().split(QLatin1Char('\t'));
		if (parts.size() == 3 && parts[0].toDouble() >= g_disconnectAsked - 1) {
			g_disconnectAsked = 0;
			const bool ok = parts[1] == QStringLiteral("ok");
			setDockStatus(ok ? QStringLiteral("Disconnected") : parts[2], !ok);
			if (g_dockDisconnect)
				g_dockDisconnect->setEnabled(true);
			QTimer::singleShot(ok ? 8000 : 20000, []() {
				if (g_disconnectAsked <= 0)
					setDockStatus(QString());
			});
			return;
		}
	}
	if (nowSeconds() - g_disconnectAsked > 15) {
		g_disconnectAsked = 0;
		QFile::remove(QDir::homePath() + QStringLiteral("/wd_monitor/command.txt"));
		setDockStatus(QStringLiteral("No answer - is wd_monitor running?"), true);
		if (g_dockDisconnect)
			g_dockDisconnect->setEnabled(true);
	}
}

/* obs-websocket request "disconnect" {} -> {"ok": true/false} (Stream Deck) */
void onDisconnectRequest(obs_data_t *, obs_data_t *response, void *)
{
	bool ok = false;
	obs_queue_task(
		OBS_TASK_UI, [](void *param) { *static_cast<bool *>(param) = requestDisconnect(); }, &ok, true);
	obs_data_set_bool(response, "ok", ok);
}

/* ------------------------------------------------------------ auto record (in search)
 * wd_monitor.py writes %USERPROFILE%\wd_monitor\wd_searches.txt, one line per
 * change: "id<TAB>search|skipped|joined<TAB>label". "Auto rec start (in search)"
 * starts recording at "search"; at "skipped" the recording stops and the clip
 * goes to the Recycle Bin (no rename window); at "joined" it simply goes on and
 * the invasion handling above (Auto rec stop) takes over. */

QHash<QString, QString> g_searchStates; /* id -> last state seen */
bool g_searchPrimed = false;
QString g_searchRec;            /* search this recording was started for, "" = none */
bool g_deleteAfterStop = false; /* the recording being stopped is a skip: delete it */

void checkSearches()
{
	QFile f(QDir::homePath() + QStringLiteral("/wd_monitor/wd_searches.txt"));
	QList<QPair<QString, QString>> changes;
	if (f.open(QIODevice::ReadOnly)) {
		/* the file has a "search" line and later a "skipped" / "joined" line for the
		 * same id: only the LATEST state of each id counts */
		QStringList order;
		QHash<QString, QString> latest;
		for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
			const QStringList parts = line.trimmed().split(QLatin1Char('\t'));
			if (parts.size() < 2)
				continue;
			if (!latest.contains(parts[0]))
				order << parts[0];
			latest.insert(parts[0], parts[1]);
		}
		for (const QString &id : order) {
			const QString state = latest.value(id);
			if (g_searchStates.value(id) != state) {
				g_searchStates.insert(id, state);
				changes << qMakePair(id, state);
			}
		}
	}
	if (!g_searchPrimed) { /* only react to what happens from now on */
		g_searchPrimed = true;
		return;
	}
	for (const auto &c : changes) {
		const QString &id = c.first, &state = c.second;
		if (state == QStringLiteral("search")) {
			if (!g_settings.master || !g_settings.autoSearch || obs_frontend_recording_active() ||
			    !g_searchRec.isEmpty())
				continue;
			obs_log(LOG_INFO, "Someone has you in search (%s) - starting recording", id.toUtf8().constData());
			g_searchRec = id;
			g_autoStarted = true;
			obs_frontend_recording_start();
		} else if (id == g_searchRec && state == QStringLiteral("joined")) {
			obs_log(LOG_INFO, "They came in - recording goes on");
			g_searchRec.clear();
		} else if (id == g_searchRec && state == QStringLiteral("skipped")) {
			g_searchRec.clear();
			if (obs_frontend_recording_active() && g_autoStarted) {
				obs_log(LOG_INFO, "They skipped you - stopping and deleting the recording");
				g_deleteAfterStop = true;
				obs_frontend_recording_stop();
			}
		}
	}
}

void checkMonitorSessions()
{
	checkDisconnectResult();
	checkSearches();
	if (!g_settings.master || (!g_settings.autoStart && !g_settings.autoStop && !g_settings.autoSearch)) {
		g_watcherPrimed = false; /* re-read the file fresh when turned on again */
		return;
	}
	const QList<MonitorSession> sessions = readMonitorSessions();

	if (!g_watcherPrimed) {
		/* Only react to invasions that begin from now on. */
		g_seenSessions.clear();
		for (const MonitorSession &m : sessions)
			g_seenSessions.insert(m.id);
		g_watcherPrimed = true;
		return;
	}

	const double now = nowSeconds();
	for (const MonitorSession &m : sessions) {
		if (!isInvasion(m) || m.end > 0)
			continue;
		/* a new invasion that is still running, or one that came back after a reconnect */
		const bool reopened = g_endedSessions.remove(m.id);
		if (!reopened && (g_seenSessions.contains(m.id) || now - m.start > 120))
			continue;
		g_seenSessions.insert(m.id);
		g_recordingFor = m.id;
		if (obs_frontend_recording_active()) {
			obs_log(LOG_INFO, "Invasion started (%s) - already recording", m.label.toUtf8().constData());
		} else if (g_settings.autoStart) {
			obs_log(LOG_INFO, "Invasion started (%s) - starting recording", m.label.toUtf8().constData());
			g_autoStarted = true;
			obs_frontend_recording_start();
		}
	}

	if (g_recordingFor.isEmpty())
		return;
	for (const MonitorSession &m : sessions) {
		if (m.id != g_recordingFor || m.end <= 0)
			continue;
		obs_log(LOG_INFO, "Invasion ended (%s)", m.label.toUtf8().constData());
		g_endedSessions.insert(m.id);
		g_recordingFor.clear();
		if (g_settings.autoStop && obs_frontend_recording_active()) {
			obs_log(LOG_INFO, "Stopping recording");
			obs_frontend_recording_stop();
		}
		break;
	}
}

/* ------------------------------------------------------------ settings dialog */

void showSettingsDialog()
{
	QDialog dlg(mainWindow());
	dlg.setWindowTitle(QStringLiteral("WD monitoring"));

	auto *enabled = new QCheckBox(QStringLiteral("Ask for a name when recording stops"));
	enabled->setChecked(g_settings.enabled);

	auto *useTimeout = new QCheckBox(QStringLiteral("Close automatically if I don't type anything"));
	useTimeout->setChecked(g_settings.useTimeout);

	auto *seconds = new QSpinBox;
	seconds->setRange(3, 3600);
	seconds->setSuffix(QStringLiteral(" s"));
	seconds->setValue(g_settings.timeout);
	seconds->setEnabled(g_settings.useTimeout);
	QObject::connect(useTimeout, &QCheckBox::toggled, seconds, &QWidget::setEnabled);

	auto *useMonitor = new QCheckBox(QStringLiteral("Fill in the name detected by the Watch Dogs monitor"));
	useMonitor->setChecked(g_settings.useMonitor);
	useMonitor->setToolTip(monitorSessionsPath());
	auto savedMonitor = std::make_shared<bool>(g_settings.useMonitor);
	auto followRenamer = [=](bool on) {
		QSignalBlocker block(useMonitor);
		useMonitor->setEnabled(on);
		useMonitor->setChecked(on && *savedMonitor);
	};
	QObject::connect(useMonitor, &QCheckBox::toggled, [=](bool v) { *savedMonitor = v; });
	QObject::connect(enabled, &QCheckBox::toggled, &dlg, followRenamer);
	followRenamer(g_settings.enabled);

	auto *autoSearch = new QCheckBox(QStringLiteral("Start recording when someone finds me in search "
							"(deleted if they skip me)"));
	autoSearch->setChecked(g_settings.autoSearch);
	auto *autoStart = new QCheckBox(QStringLiteral("Start recording when someone invades me (Watch Dogs monitor)"));
	autoStart->setChecked(g_settings.autoStart);
	auto *autoStop = new QCheckBox(QStringLiteral("Stop recording when the invasion ends"));
	autoStop->setChecked(g_settings.autoStop);

	auto *test = new QPushButton(QStringLiteral("Test dialog on last recording"));
	QObject::connect(test, &QPushButton::clicked, &dlg, []() { showDialogForLastRecording(false); });

	auto *master = new QCheckBox(QStringLiteral("Enable WD monitoring"));
	master->setChecked(g_settings.master);
	master->setToolTip(QStringLiteral("Off: the whole plugin is off and the WD monitoring dock is grayed out. "
					  "Your other settings are kept."));
	auto *inner = new QWidget;
	inner->setEnabled(g_settings.master);
	QObject::connect(master, &QCheckBox::toggled, inner, &QWidget::setEnabled);

	auto *form = new QFormLayout(inner);
	form->setContentsMargins(0, 0, 0, 0);
	form->addRow(enabled);
	form->addRow(useTimeout);
	form->addRow(QStringLiteral("Timeout:"), seconds);
	form->addRow(useMonitor);
	auto *tagWords = new QLineEdit(g_settings.tagWords);
	tagWords->setToolTip(QStringLiteral("When you save a name the Watch Dogs monitor filled in, everything before "
					    "the first of these words is remembered as the player's name (Xbox). "
					    "Words added with Stream Deck buttons count too."));
	form->addRow(QStringLiteral("Not part of a name:"), tagWords);
	form->addRow(autoSearch);
	form->addRow(autoStart);
	form->addRow(autoStop);
	form->addRow(test);

	auto *openNames = new QPushButton(QStringLiteral("Open remembered names (names.txt)"));
	QObject::connect(openNames, &QPushButton::clicked, &dlg, []() {
		ensureNamesFile();
		QDesktopServices::openUrl(QUrl::fromLocalFile(namesPath()));
	});
	form->addRow(openNames);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

	auto *layout = new QVBoxLayout(&dlg);
	layout->addWidget(master);
	layout->addWidget(inner);
	layout->addWidget(buttons);

	if (dlg.exec() == QDialog::Accepted) {
		g_settings.useTimeout = useTimeout->isChecked();
		g_settings.timeout = seconds->value();
		g_settings.tagWords = tagWords->text().trimmed();
		setFlag(g_settings.useMonitor, g_dockMonitor, *savedMonitor, "Name by WDmon");
		setFlag(g_settings.autoSearch, g_dockAutoSearch, autoSearch->isChecked(), "Auto start recording (in search)");
		setFlag(g_settings.autoStart, g_dockAutoStart, autoStart->isChecked(), "Auto start recording");
		setFlag(g_settings.autoStop, g_dockAutoStop, autoStop->isChecked(), "Auto stop recording");
		setEnabled(enabled->isChecked()); /* also saves */
		setMaster(master->isChecked());
		if (g_dockInner)
			g_dockInner->setToolTip(g_settings.master ? QString()
						: QStringLiteral("WD monitoring is turned off in Tools - WD monitoring"));
	}
}

/* ------------------------------------------------------------ dock */

void createDock()
{
	auto *widget = new QWidget;
	auto *check = new QCheckBox(QStringLiteral("Recording Renamer"), widget);
	check->setChecked(g_settings.enabled);
	check->setToolTip(QStringLiteral("Ask for a name when a recording stops"));
	QObject::connect(check, &QCheckBox::toggled, [](bool on) { setEnabled(on); });
	g_dockCheck = check;

	auto *searchBox = new QCheckBox(QStringLiteral("Auto rec start (in search)"), widget);
	searchBox->setChecked(g_settings.autoSearch);
	searchBox->setToolTip(QStringLiteral("Start recording as soon as a player finds you in their search. If they "
					     "skip you, the recording stops and goes to the Recycle Bin; if they come "
					     "in, it goes on (needs wd_monitor.py)"));
	QObject::connect(searchBox, &QCheckBox::toggled, [](bool on) {
		setFlag(g_settings.autoSearch, g_dockAutoSearch, on, "Auto start recording (in search)");
	});
	g_dockAutoSearch = searchBox;

	auto *startBox = new QCheckBox(QStringLiteral("Auto rec start (invaded)"), widget);
	startBox->setChecked(g_settings.autoStart);
	startBox->setToolTip(QStringLiteral("Start recording when someone invades you (needs wd_monitor.py)"));
	QObject::connect(startBox, &QCheckBox::toggled,
			 [](bool on) { setFlag(g_settings.autoStart, g_dockAutoStart, on, "Auto start recording"); });
	g_dockAutoStart = startBox;

	auto *stopBox = new QCheckBox(QStringLiteral("Auto rec stop (invaded)"), widget);
	stopBox->setChecked(g_settings.autoStop);
	stopBox->setToolTip(QStringLiteral("Stop recording when the invasion ends (needs wd_monitor.py)"));
	QObject::connect(stopBox, &QCheckBox::toggled,
			 [](bool on) { setFlag(g_settings.autoStop, g_dockAutoStop, on, "Auto stop recording"); });
	g_dockAutoStop = stopBox;

	auto *monBox = new QCheckBox(QStringLiteral("Name by WDmon"), widget);
	monBox->setChecked(g_settings.useMonitor);
	monBox->setToolTip(QStringLiteral("Fill in the name detected by the Watch Dogs monitor"));
	QObject::connect(monBox, &QCheckBox::toggled,
			 [](bool on) { setFlag(g_settings.useMonitor, g_dockMonitor, on, "Name by WDmon"); });
	g_dockMonitor = monBox;

	auto *disconnect = new QPushButton(QStringLiteral("Disconnect session"), widget);
	disconnect->setToolTip(QStringLiteral("Briefly cuts the network port of the console that is in a session "
					      "(PS4 or Xbox) on the switch, which drops the current Watch Dogs online "
					      "session (needs wd_monitor.py with the switch set up)"));
	QObject::connect(disconnect, &QPushButton::clicked, []() { requestDisconnect(); });
	g_dockDisconnect = disconnect;

	auto *status = new QLabel(widget);
	status->setWordWrap(true);
	status->setVisible(false);
	g_dockStatus = status;

	updateDockMonitorBox();

	auto *inner = new QWidget(widget);
	auto *layout = new QVBoxLayout(inner);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(check);
	layout->addWidget(monBox);
	layout->addWidget(searchBox);
	layout->addWidget(startBox);
	layout->addWidget(stopBox);
	layout->addSpacing(6);
	layout->addWidget(disconnect);
	layout->addWidget(status);
	inner->setEnabled(g_settings.master);
	inner->setToolTip(g_settings.master ? QString()
					    : QStringLiteral("WD monitoring is turned off in Tools - WD monitoring"));
	g_dockInner = inner;

	auto *outer = new QVBoxLayout(widget);
	outer->addWidget(inner);
	outer->addStretch(1);

	if (!obs_frontend_add_dock_by_id(DOCK_ID, "WD monitoring", widget))
		obs_log(LOG_WARNING, "Could not add the WD monitoring dock");
}

/* ------------------------------------------------------------ OBS events */

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_RECORDING_STARTED) {
		g_recordingStart = nowSeconds();
		return;
	}
	if (event == OBS_FRONTEND_EVENT_RECORDING_STOPPED) {
		g_autoStarted = false;
		g_recordingFor.clear();
		g_searchRec.clear();
		if (g_deleteAfterStop) { /* a player found you and skipped: no clip, no rename window */
			g_deleteAfterStop = false;
			g_recordingStart = 0;
			char *last = obs_frontend_get_last_recording();
			const QString path = QString::fromUtf8(last ? last : "");
			bfree(last);
			if (!path.isEmpty()) {
				obs_log(LOG_INFO, "Deleting the skipped recording '%s'", path.toUtf8().constData());
				QTimer::singleShot(500, [path]() { trashWithRetry(path, 0); });
			}
			return;
		}
	}
	if (event != OBS_FRONTEND_EVENT_RECORDING_STOPPED || !g_settings.master || !g_settings.enabled)
		return;
	const double recStart = g_recordingStart;
	const double recEnd = nowSeconds();
	g_recordingStart = 0;

	char *p = obs_frontend_get_last_recording();
	if (!p || !*p) {
		bfree(p);
		obs_log(LOG_WARNING, "Recording stopped, but OBS did not report the file path");
		return;
	}
	const QString path = QString::fromUtf8(p);
	bfree(p);

	/* Let OBS finish its own stop handling first. */
	QTimer::singleShot(300, [path, recStart, recEnd]() { showRenameDialog(path, true, recStart, recEnd); });
}

} // namespace

/* The plugin used to be called obs-recording-renamer: bring its settings and
 * remembered names over to the new config folder (wd-monitoring) once. */
void migrateOldConfig()
{
	char *p = obs_module_config_path("");
	if (!p)
		return;
	const QString newDir = QDir::cleanPath(QString::fromUtf8(p));
	bfree(p);
	const QString oldDir = QFileInfo(newDir).dir().filePath(QStringLiteral("obs-recording-renamer"));
	if (!QFileInfo::exists(oldDir) || QFileInfo::exists(newDir + QStringLiteral("/settings.json")))
		return;
	QDir().mkpath(newDir);
	for (const char *name : {"settings.json", "names.txt"}) {
		const QString from = oldDir + QLatin1Char('/') + QLatin1String(name);
		const QString to = newDir + QLatin1Char('/') + QLatin1String(name);
		if (QFileInfo::exists(from) && !QFileInfo::exists(to))
			QFile::copy(from, to);
	}
	obs_log(LOG_INFO, "Copied settings from the old obs-recording-renamer config folder");
}

bool obs_module_load(void)
{
	migrateOldConfig();
	loadSettings();
	ensureNamesFile();

	auto *action = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction("WD monitoring"));
	QObject::connect(action, &QAction::triggered, []() { showSettingsDialog(); });

	createDock();

	auto *watcher = new QTimer(mainWindow());
	watcher->setInterval(1000);
	QObject::connect(watcher, &QTimer::timeout, []() { checkMonitorSessions(); });
	watcher->start();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);

	obs_log(LOG_INFO, "Recording Renamer loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_post_load(void)
{
	g_vendor = obs_websocket_register_vendor("recording-renamer");
	if (!g_vendor) {
		obs_log(LOG_WARNING, "obs-websocket not available - Stream Deck buttons will not work");
		return;
	}
	if (!obs_websocket_vendor_register_request(g_vendor, "add_word", onAddWordRequest, nullptr))
		obs_log(LOG_WARNING, "Could not register the add_word request");
	if (!obs_websocket_vendor_register_request(g_vendor, "remove_word", onRemoveWordRequest, nullptr))
		obs_log(LOG_WARNING, "Could not register the remove_word request");
	if (!obs_websocket_vendor_register_request(g_vendor, "delete_recording", onDeleteRequest, nullptr))
		obs_log(LOG_WARNING, "Could not register the delete_recording request");
	if (!obs_websocket_vendor_register_request(g_vendor, "save", onSaveRequest, nullptr))
		obs_log(LOG_WARNING, "Could not register the save request");
	if (!obs_websocket_vendor_register_request(g_vendor, "disconnect", onDisconnectRequest, nullptr))
		obs_log(LOG_WARNING, "Could not register the disconnect request");
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
	obs_log(LOG_INFO, "Recording Renamer unloaded");
}
