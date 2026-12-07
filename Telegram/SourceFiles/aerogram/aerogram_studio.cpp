/*
This file is part of AeroGram Desktop (based on Telegram Desktop).
*/
#include "aerogram/aerogram_studio.h"

#include "api/api_common.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/options.h"
#include "base/qt/qt_common_adapters.h"
#include "base/unixtime.h"
#include "boxes/connection_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "core/mime_type.h"
#include "core/version.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_entry.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_key.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_message.h"
#include "history/view/history_view_quick_action.h"
#include "info/profile/info_profile_actions.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "settings/cloud_password/settings_cloud_password_common.h"
#include "settings/settings_common.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <tgcalls/Instance.h>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QImage>
#include <QtGui/QPixmapCache>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <array>

#ifdef Q_OS_WIN
#include <windows.h>
#pragma comment(lib, "Dnsapi.lib")
#endif // Q_OS_WIN

namespace AeroGram {
namespace {

constexpr auto kMaxArchiveEntries = 350;

[[nodiscard]] const QString &EditHistoryMarker() {
	static const auto kMarker = u"\n\n─── ✏️ Oldingi tahrir"_q;
	return kMarker;
}

struct MsgKey {
	uint64 peer = 0;
	int64 msg = 0;

	friend inline auto operator<=>(const MsgKey &, const MsgKey &) = default;
};

struct DeletedEntry {
	uint64 peerId = 0;
	int64 msgId = 0;
	QString chatName;
	QString senderName;
	QString timeText;
	QString text;
};

struct EditEntry {
	uint64 peerId = 0;
	int64 msgId = 0;
	QString chatName;
	QString senderName;
	QString timeText;
	QString oldText;
	QString newText;
};

struct StudioState {
	bool loaded = false;
	bool ghostBlur = false;
	bool stealthMode = false;
	bool vaultSubtleNotify = true;
	bool screenshotProtection = false;
	bool ghostDontRead = false;
	bool ghostDontSendTyping = false;
	bool ghostStayOffline = false;
	bool ghostHideStoryViews = false;
	bool saveDeletedMessages = true;
	bool saveEditHistory = true;
	bool saveOnceMedia = true;
	bool forwardWithoutAuthor = false;
	bool forwardWithoutCaption = false;
	bool confirmBeforeCall = false;
	bool showSecondsInTime = false;
	bool hdCallQuality = true;
	bool lowMemoryMode = false;
	QString pinHash;
	QString dismissedUpdateTag;
	base::flat_set<uint64> hiddenPeers;
};

struct ArchiveState {
	bool loaded = false;
	base::flat_set<MsgKey> deletedKeys;
	base::flat_set<MsgKey> onceSavedKeys;
	base::flat_map<MsgKey, std::vector<QString>> editVersions;
	std::vector<DeletedEntry> deletedEntries;
	std::vector<EditEntry> editEntries;
};

StudioState &State() {
	static StudioState s;
	return s;
}

ArchiveState &ArchiveData() {
	static ArchiveState a;
	return a;
}

rpl::event_stream<bool> &ScreenshotStream() {
	static rpl::event_stream<bool> stream;
	return stream;
}

QString ConfigPath() {
	return cWorkingDir() + u"tdata/aerogram_studio.json"_q;
}

QString ArchivePath() {
	return cWorkingDir() + u"tdata/aerogram_history.json"_q;
}

QString HashPin(const QString &pin) {
	const auto trimmed = pin.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	const auto payload = QByteArray("aerogram-vault-v1:") + trimmed.toUtf8();
	return QString::fromLatin1(
		QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
}

void EnsureLoaded() {
	auto &s = State();
	if (s.loaded) {
		return;
	}
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	s.loaded = true;
	QFile f(ConfigPath());
	if (!f.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto doc = QJsonDocument::fromJson(f.readAll());
	if (!doc.isObject()) {
		return;
	}
	const auto obj = doc.object();
	s.ghostBlur = obj.value(u"ghostBlur"_q).toBool(false);
	s.stealthMode = obj.value(u"stealthMode"_q).toBool(false);
	s.vaultSubtleNotify = obj.value(u"vaultSubtleNotify"_q).toBool(true);
	s.screenshotProtection = obj.value(u"screenshotProtection"_q).toBool(false);
	s.ghostDontRead = obj.value(u"ghostDontRead"_q).toBool(false);
	s.ghostDontSendTyping = obj.value(u"ghostDontSendTyping"_q).toBool(false);
	s.ghostStayOffline = obj.value(u"ghostStayOffline"_q).toBool(false);
	s.ghostHideStoryViews = obj.value(u"ghostHideStoryViews"_q).toBool(false);
	s.saveDeletedMessages = obj.value(u"saveDeletedMessages"_q).toBool(true);
	s.saveEditHistory = obj.value(u"saveEditHistory"_q).toBool(true);
	s.saveOnceMedia = obj.value(u"saveOnceMedia"_q).toBool(true);
	s.forwardWithoutAuthor = obj.value(u"forwardWithoutAuthor"_q).toBool(false);
	s.forwardWithoutCaption = obj.value(u"forwardWithoutCaption"_q).toBool(false);
	s.confirmBeforeCall = obj.value(u"confirmBeforeCall"_q).toBool(false);
	s.showSecondsInTime = obj.value(u"showSecondsInTime"_q).toBool(false);
	s.hdCallQuality = obj.value(u"hdCallQuality"_q).toBool(true);
	s.lowMemoryMode = obj.value(u"lowMemoryMode"_q).toBool(false);
	s.pinHash = obj.value(u"pinHash"_q).toString();
	s.dismissedUpdateTag = obj.value(u"dismissedUpdateTag"_q).toString();
	const auto arr = obj.value(u"hiddenPeers"_q).toArray();
	for (const auto &v : arr) {
		bool ok = false;
		const auto id = v.toString().toULongLong(&ok);
		if (ok && id != 0) {
			s.hiddenPeers.emplace(id);
		}
	}
}

void SaveConfig() {
	EnsureLoaded();
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	QDir().mkpath(dir + u"tdata"_q);
	const auto &s = State();
	QJsonArray arr;
	for (const auto id : s.hiddenPeers) {
		arr.append(QString::number(id));
	}
	QJsonObject obj;
	obj.insert(u"ghostBlur"_q, s.ghostBlur);
	obj.insert(u"stealthMode"_q, s.stealthMode);
	obj.insert(u"vaultSubtleNotify"_q, s.vaultSubtleNotify);
	obj.insert(u"screenshotProtection"_q, s.screenshotProtection);
	obj.insert(u"ghostDontRead"_q, s.ghostDontRead);
	obj.insert(u"ghostDontSendTyping"_q, s.ghostDontSendTyping);
	obj.insert(u"ghostStayOffline"_q, s.ghostStayOffline);
	obj.insert(u"ghostHideStoryViews"_q, s.ghostHideStoryViews);
	obj.insert(u"saveDeletedMessages"_q, s.saveDeletedMessages);
	obj.insert(u"saveEditHistory"_q, s.saveEditHistory);
	obj.insert(u"saveOnceMedia"_q, s.saveOnceMedia);
	obj.insert(u"forwardWithoutAuthor"_q, s.forwardWithoutAuthor);
	obj.insert(u"forwardWithoutCaption"_q, s.forwardWithoutCaption);
	obj.insert(u"confirmBeforeCall"_q, s.confirmBeforeCall);
	obj.insert(u"showSecondsInTime"_q, s.showSecondsInTime);
	obj.insert(u"hdCallQuality"_q, s.hdCallQuality);
	obj.insert(u"lowMemoryMode"_q, s.lowMemoryMode);
	obj.insert(u"pinHash"_q, s.pinHash);
	obj.insert(u"dismissedUpdateTag"_q, s.dismissedUpdateTag);
	obj.insert(u"hiddenPeers"_q, arr);
	QFile f(ConfigPath());
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
	}
}

void EnsureArchiveLoaded() {
	auto &a = ArchiveData();
	if (a.loaded) {
		return;
	}
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	a.loaded = true;
	QFile f(ArchivePath());
	if (!f.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto doc = QJsonDocument::fromJson(f.readAll());
	if (!doc.isObject()) {
		return;
	}
	const auto obj = doc.object();
	for (const auto &v : obj.value(u"deleted"_q).toArray()) {
		const auto o = v.toObject();
		bool okP = false;
		bool okM = false;
		const auto peerId = o.value(u"p"_q).toString().toULongLong(&okP);
		const auto msgId = o.value(u"m"_q).toString().toLongLong(&okM);
		if (okP && okM) {
			a.deletedKeys.emplace(MsgKey{ peerId, msgId });
			a.deletedEntries.push_back(DeletedEntry{
				.peerId = peerId,
				.msgId = msgId,
				.chatName = o.value(u"c"_q).toString(),
				.senderName = o.value(u"s"_q).toString(),
				.timeText = o.value(u"t"_q).toString(),
				.text = o.value(u"x"_q).toString(),
			});
		}
	}
	for (const auto &v : obj.value(u"edits"_q).toArray()) {
		const auto o = v.toObject();
		bool okP = false;
		bool okM = false;
		const auto peerId = o.value(u"p"_q).toString().toULongLong(&okP);
		const auto msgId = o.value(u"m"_q).toString().toLongLong(&okM);
		const auto oldText = o.value(u"o"_q).toString();
		if (okP && okM) {
			if (!oldText.isEmpty()) {
				a.editVersions[MsgKey{ peerId, msgId }].push_back(oldText);
			}
			a.editEntries.push_back(EditEntry{
				.peerId = peerId,
				.msgId = msgId,
				.chatName = o.value(u"c"_q).toString(),
				.senderName = o.value(u"s"_q).toString(),
				.timeText = o.value(u"t"_q).toString(),
				.oldText = oldText,
				.newText = o.value(u"n"_q).toString(),
			});
		}
	}
}

void SaveArchive() {
	EnsureArchiveLoaded();
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	QDir().mkpath(dir + u"tdata"_q);
	const auto &a = ArchiveData();
	QJsonArray delArr;
	for (const auto &e : a.deletedEntries) {
		QJsonObject o;
		o.insert(u"p"_q, QString::number(e.peerId));
		o.insert(u"m"_q, QString::number(e.msgId));
		o.insert(u"c"_q, e.chatName);
		o.insert(u"s"_q, e.senderName);
		o.insert(u"t"_q, e.timeText);
		o.insert(u"x"_q, e.text);
		delArr.append(o);
	}
	QJsonArray editArr;
	for (const auto &e : a.editEntries) {
		QJsonObject o;
		o.insert(u"p"_q, QString::number(e.peerId));
		o.insert(u"m"_q, QString::number(e.msgId));
		o.insert(u"c"_q, e.chatName);
		o.insert(u"s"_q, e.senderName);
		o.insert(u"t"_q, e.timeText);
		o.insert(u"o"_q, e.oldText);
		o.insert(u"n"_q, e.newText);
		editArr.append(o);
	}
	QJsonObject root;
	root.insert(u"deleted"_q, delArr);
	root.insert(u"edits"_q, editArr);
	QFile f(ArchivePath());
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
	}
}

QString StripEditMarker(const QString &text) {
	const auto idx = text.indexOf(EditHistoryMarker());
	return (idx >= 0) ? text.left(idx).trimmed() : text.trimmed();
}

void RepaintAllWindows() {
	Core::App().refreshApplicationIcon();
	if (const auto w = Core::App().activeWindow()) {
		w->widget()->update();
	}
}

void SyncGhostOnlineStatus(bool stayOffline) {
	for (const auto &entry : Core::App().domain().accounts()) {
		if (entry.account && entry.account->sessionExists()) {
			auto &updates = entry.account->session().updates();
			if (stayOffline) {
				updates.forceOffline(true);
			} else {
				updates.updateOnline(crl::now());
			}
		}
	}
}

void RefreshActiveWindowReadState() {
	if (const auto w = Core::App().activePrimaryWindow()) {
		if (const auto widget = w->widget()) {
			widget->checkActivation();
		}
	}
}

bool SetBool(bool &target, bool enabled, Fn<void()> after = nullptr) {
	EnsureLoaded();
	if (target == enabled) {
		return false;
	}
	target = enabled;
	SaveConfig();
	if (after) {
		after();
	}
	return true;
}

void VerifyPinBox(
		not_null<Ui::GenericBox*> box,
		Fn<void()> onSuccess) {
	box->setTitle(rpl::single(u"Maxfiy Chatlar Seyfi"_q));
	box->setWidth(st::boxWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Maxfiy Seyfni ochish uchun PIN kodingizni kiriting:"_q,
		st::boxLabel));

	const auto field = Settings::CloudPassword::AddPasswordField(
		content,
		rpl::single(u"PIN kod (kamida 4 belgi)"_q),
		QString(),
		st::settingLocalPasscodeInputField);
	const auto error = Settings::CloudPassword::AddError(
		content,
		field,
		st::settingLocalPasscodeError,
		st::changePhoneDescriptionPadding);

	const auto submit = [=] {
		const auto entered = field->text().trimmed();
		if (Vault::MatchesPin(entered)) {
			const auto weak = base::make_weak(box);
			if (onSuccess) {
				onSuccess();
			}
			if (const auto strong = weak.get()) {
				strong->closeBox();
			}
			return;
		}
		field->setFocus();
		field->selectAll();
		field->showError();
		error->setText(u"PIN kod noto‘g‘ri!"_q);
		error->show();
	};

	QObject::connect(field, &Ui::MaskedInputField::submitted, submit);
	box->addButton(rpl::single(u"Ochish"_q), submit);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	box->setFocusCallback([=] { field->setFocusFast(); });
}

void SetPinBox(
		not_null<Ui::GenericBox*> box,
		Fn<void()> onDone) {
	box->setTitle(rpl::single(Vault::HasPin()
		? u"Maxfiy Seyf PIN kodini o‘zgartirish"_q
		: u"Maxfiy Seyf PIN kodini o‘rnatish"_q));
	box->setWidth(st::boxWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Kamida 4 ta raqam yoki harfdan iborat PIN kiriting. Qidiruv maydoniga shu PIN ni yozsangiz Seyf darhol ochiladi:"_q,
		st::boxLabel));

	const auto field = Settings::CloudPassword::AddPasswordField(
		content,
		rpl::single(u"Yangi PIN kod"_q),
		QString(),
		st::settingLocalPasscodeInputField);
	const auto error = Settings::CloudPassword::AddError(
		content,
		field,
		st::settingLocalPasscodeError,
		st::changePhoneDescriptionPadding);

	const auto submit = [=] {
		const auto pin = field->text().trimmed();
		if (pin.size() < 4) {
			field->showError();
			error->setText(u"Kamida 4 ta belgi kiriting."_q);
			error->show();
			return;
		}
		EnsureLoaded();
		State().pinHash = HashPin(pin);
		SaveConfig();
		const auto weak = base::make_weak(box);
		if (onDone) {
			onDone();
		}
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
	};

	QObject::connect(field, &Ui::MaskedInputField::submitted, submit);
	box->addButton(tr::lng_settings_save(), submit);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	box->setFocusCallback([=] { field->setFocusFast(); });
}

void AddChatPickerBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	box->setTitle(rpl::single(u"Chatni Maxfiy Seyfga yashirish"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Asosiy ro‘yxatdan yashiriladigan suhbatni tanlang (istalgan chatga o‘ng tugma bosib ham yashirish mumkin):"_q,
		st::boxLabel));
	Ui::AddSkip(content);

	const auto list = controller->session().data().chatsList()->indexed();
	auto shownCount = 0;
	for (const auto &row : *list) {
		const auto history = row->history();
		if (!history || Vault::IsHidden(history->peer->id.value)) {
			continue;
		}
		const auto peer = history->peer;
		const auto name = peer->isSelf()
			? tr::lng_saved_messages(tr::now)
			: peer->name();
		Settings::AddButtonWithIcon(
			content,
			rpl::single(name),
			st::settingsButton,
			{ &st::menuIconLock }
		)->setClickedCallback([=, weak = base::make_weak(box)] {
			EnsureLoaded();
			State().hiddenPeers.emplace(peer->id.value);
			SaveConfig();
			history->updateChatListExistence();
			if (controller->activeChatCurrent().history() == history) {
				controller->clearSectionStack();
			}
			Vault::NotifyChanged();
			controller->showToast(u"Chat Maxfiy Seyfga yashirildi"_q);
			if (const auto strong = weak.get()) {
				strong->closeBox();
			}
			Vault::ShowVaultBox(controller, true);
		});
		if (++shownCount >= 100) {
			break;
		}
	}
	if (!shownCount) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Yashirish uchun faol chatlar topilmadi."_q,
			st::boxLabel));
	}
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildVaultBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	box->setTitle(rpl::single(u"Maxfiy Chatlar Seyfi"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Yashirilgan chatlar umumiy ro‘yxat, qidiruv va bildirishnomalardan yashiriladi. Tez ochish: Ctrl+Shift+H yoki Qidiruvga PIN yozing."_q,
		st::boxLabel));
	Ui::AddSkip(content);

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"+ Chatni seyfga qo‘shish"_q),
		st::settingsButton,
		{ &st::menuIconShowInFolder }
	)->setClickedCallback([=, weak = base::make_weak(box)] {
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
		controller->show(Box(AddChatPickerBox, controller));
	});

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"PIN kodni o‘zgartirish"_q),
		st::settingsButton,
		{ &st::menuIconLock }
	)->setClickedCallback([=] {
		Vault::ShowSetPinBox(controller, [=] {
			controller->showToast(u"PIN kod yangilandi"_q);
		});
	});

	Ui::AddDivider(content);
	Ui::AddSkip(content);

	const auto ids = Vault::HiddenPeerIds();
	if (ids.empty()) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Seyf hozircha bo‘sh. Istalgan chat ustiga o‘ng tugma bosib «Maxfiy seyfga yashirish» ni tanlang."_q,
			st::boxLabel));
	} else {
		for (const auto rawId : ids) {
			const auto peer = controller->session().data().peer(PeerId(rawId));
			const auto history = controller->session().data().historyLoaded(PeerId(rawId));
			const auto unread = history ? history->unreadCount() : 0;
			const auto unreadMark = history && history->unreadMark();
			const auto openLabel = (unread > 0)
				? u"%1 yangi · Ochish"_q.arg(unread)
				: (unreadMark ? u"Yangi · Ochish"_q : u"Ochish"_q);
			const auto name = peer->isSelf()
				? tr::lng_saved_messages(tr::now)
				: (peer->name().isEmpty()
					? u"Chat #%1"_q.arg(rawId)
					: peer->name());
			Settings::AddButtonWithLabel(
				content,
				rpl::single(name),
				rpl::single(openLabel),
				st::settingsButton,
				{ &st::menuIconProfile }
			)->setClickedCallback([=, weak = base::make_weak(box)] {
				if (const auto strong = weak.get()) {
					strong->closeBox();
				}
				controller->showPeerHistory(peer);
			});

			Settings::AddButtonWithIcon(
				content,
				rpl::single(u"↑ «%1» ni seyfdan chiqarish"_q.arg(name)),
				st::settingsButton,
				{ &st::menuIconUnarchive }
			)->setClickedCallback([=, weak = base::make_weak(box)] {
				EnsureLoaded();
				State().hiddenPeers.remove(rawId);
				SaveConfig();
				controller->session().data().history(PeerId(rawId))->updateChatListExistence();
				Vault::NotifyChanged();
				controller->showToast(u"Chat umumiy ro‘yxatga qaytarildi"_q);
				if (const auto strong = weak.get()) {
					strong->closeBox();
				}
				Vault::ShowVaultBox(controller, true);
			});
		}
	}

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildDeletedBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	EnsureArchiveLoaded();
	const auto &entries = ArchiveData().deletedEntries;
	box->setTitle(rpl::single(u"Saqlangan o‘chirilgan xabarlar"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Suhbatdosh o‘chirgan xabarlar chat ichida «🗑 o‘chirilgan» belgisi bilan saqlanadi hamda nusxasi shu arxivda turadi."_q,
		st::boxLabel));
	Ui::AddSkip(content);

	if (entries.empty()) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Hozircha saqlangan o‘chirilgan xabarlar yo‘q."_q,
			st::boxLabel));
	} else {
		const auto weakBox = base::make_weak(box);
		Settings::AddButtonWithIcon(
			content,
			rpl::single(u"O‘chirilganlar arxivini tozalash"_q),
			st::settingsButton,
			{ &st::menuIconDelete }
		)->setClickedCallback([=] {
			EnsureArchiveLoaded();
			ArchiveData().deletedEntries.clear();
			ArchiveData().deletedKeys.clear();
			SaveArchive();
			controller->showToast(u"O‘chirilgan xabarlar arxivi tozalandi"_q);
			if (const auto strong = weakBox.get()) {
				strong->closeBox();
			}
		});
		Ui::AddDivider(content);

		const auto start = int(entries.size());
		const auto minIdx = std::max(0, start - 60);
		for (int idx = start - 1; idx >= minIdx; --idx) {
			const auto &e = entries[idx];
			const auto header = u"🗑 %1 — %2 (%3)"_q
				.arg(e.chatName.isEmpty() ? u"Chat"_q : e.chatName)
				.arg(e.senderName.isEmpty() ? u"Foydalanuvchi"_q : e.senderName)
				.arg(e.timeText);
			Ui::AddSkip(content);
			Ui::AddSubsectionTitle(content, rpl::single(header));
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				e.text.isEmpty() ? u"[Media xabar]"_q : e.text,
				st::boxLabel));
			if (e.peerId != 0) {
				const auto peerId = PeerId(e.peerId);
				Settings::AddButtonWithIcon(
					content,
					rpl::single(u"Chatni ochish"_q),
					st::settingsButton,
					{ &st::menuIconShowInChat }
				)->setClickedCallback([=] {
					if (const auto strong = weakBox.get()) {
						strong->closeBox();
					}
					controller->showPeerHistory(controller->session().data().peer(peerId));
				});
			}
			Ui::AddDivider(content);
		}
	}

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildEditsBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	EnsureArchiveLoaded();
	const auto &entries = ArchiveData().editEntries;
	box->setTitle(rpl::single(u"Saqlangan tahrirlar tarixi"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Tahrirlangan xabarlarning avvalgi matnlari chat ichida xabar ostida ko‘rsatiladi va shu arxivda saqlanadi."_q,
		st::boxLabel));
	Ui::AddSkip(content);

	if (entries.empty()) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Hozircha saqlangan tahrirlar yo‘q."_q,
			st::boxLabel));
	} else {
		const auto weakBox = base::make_weak(box);
		Settings::AddButtonWithIcon(
			content,
			rpl::single(u"Tahrirlar arxivini tozalash"_q),
			st::settingsButton,
			{ &st::menuIconDelete }
		)->setClickedCallback([=] {
			EnsureArchiveLoaded();
			ArchiveData().editEntries.clear();
			ArchiveData().editVersions.clear();
			SaveArchive();
			controller->showToast(u"Tahrirlar tarixi tozalandi"_q);
			if (const auto strong = weakBox.get()) {
				strong->closeBox();
			}
		});
		Ui::AddDivider(content);

		const auto start = int(entries.size());
		const auto minIdx = std::max(0, start - 60);
		for (int idx = start - 1; idx >= minIdx; --idx) {
			const auto &e = entries[idx];
			const auto header = u"✏️ %1 — %2 (%3)"_q
				.arg(e.chatName.isEmpty() ? u"Chat"_q : e.chatName)
				.arg(e.senderName.isEmpty() ? u"Foydalanuvchi"_q : e.senderName)
				.arg(e.timeText);
			Ui::AddSkip(content);
			Ui::AddSubsectionTitle(content, rpl::single(header));
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				u"Oldingi: %1\n\nYangi: %2"_q.arg(e.oldText, e.newText),
				st::boxLabel));
			if (e.peerId != 0) {
				const auto peerId = PeerId(e.peerId);
				Settings::AddButtonWithIcon(
					content,
					rpl::single(u"Chatni ochish"_q),
					st::settingsButton,
					{ &st::menuIconShowInChat }
				)->setClickedCallback([=] {
					if (const auto strong = weakBox.get()) {
						strong->closeBox();
					}
					controller->showPeerHistory(controller->session().data().peer(peerId));
				});
			}
			Ui::AddDivider(content);
		}
	}

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildStudioBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	EnsureArchiveLoaded();
	box->setTitle(rpl::single(u"AeroGram Settings"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	const auto accCount = int(Core::App().domain().accounts().size());
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"AeroGram Desktop %1 — Maxfiylik, Ghost rejim va barcha qulay boshqaruvlar (Akkauntlar: %2 / %3)."_q
			.arg(QString::fromLatin1(AppVersionStr))
			.arg(accCount)
			.arg(Main::Domain::kMaxAccounts),
		st::boxLabel));
	Ui::AddSkip(content);

	const auto weakBox = base::make_weak(box);
	const auto reopen = [=] {
		if (const auto strong = weakBox.get()) {
			strong->closeBox();
		}
		Studio::ShowStudioBox(controller);
	};
	const auto addToggle = [&](
			const QString &title,
			const style::icon &icon,
			bool initial,
			auto &&onChanged) {
		const auto btn = Settings::AddButtonWithIcon(
			content,
			rpl::single(title),
			st::settingsButton,
			{ &icon });
		btn->toggleOn(
			rpl::single(initial)
		)->toggledChanges(
		) | rpl::on_next(
			std::forward<decltype(onChanged)>(onChanged),
			btn->lifetime());
	};
	const auto addSection = [&](const QString &title) {
		Ui::AddSkip(content);
		Ui::AddDivider(content);
		Ui::AddSkip(content);
		Ui::AddSubsectionTitle(content, rpl::single(title));
	};

	// 1. O'chirilgan xabarlar & Tahrirlar tarixi
	Ui::AddSubsectionTitle(content, rpl::single(u"Xabarlar tarixi (Anti-Delete & Edits)"_q));

	addToggle(
		u"O‘chirilgan xabarlarni saqlash"_q,
		st::menuIconDelete,
		Studio::SaveDeletedMessages(),
		[=](bool enabled) {
			Studio::SetSaveDeletedMessages(enabled);
			controller->showToast(enabled
				? u"O‘chirilgan xabarlar chatda va arxivda saqlanadi"_q
				: u"O‘chirilgan xabarlarni saqlash o‘chirildi"_q);
		});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Saqlangan o‘chirilgan xabarlar"_q),
		rpl::single(u"%1 ta"_q.arg(ArchiveData().deletedEntries.size())),
		st::settingsButton,
		{ &st::menuIconArchive }
	)->setClickedCallback([=] {
		Archive::ShowDeletedBox(controller);
	});

	addToggle(
		u"Tahrirlar tarixini saqlash"_q,
		st::menuIconEdit,
		Studio::SaveEditHistory(),
		[=](bool enabled) {
			Studio::SetSaveEditHistory(enabled);
			controller->showToast(enabled
				? u"Tahrirlar tarixi (oldingi matnlar) saqlanadi"_q
				: u"Tahrirlar tarixi o‘chirildi"_q);
		});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Saqlangan tahrirlar tarixi"_q),
		rpl::single(u"%1 ta"_q.arg(ArchiveData().editEntries.size())),
		st::settingsButton,
		{ &st::menuIconDiscussion }
	)->setClickedCallback([=] {
		Archive::ShowEditsBox(controller);
	});

	addToggle(
		u"1-martalik media & ?? bilan Saved Messages"_q,
		st::menuIconPhoto,
		Studio::SaveOnceMedia(),
		[=](bool enabled) {
			Studio::SetSaveOnceMedia(enabled);
			controller->showToast(enabled
				? u"1-martalik media saqlanadi; xabarga «??» reply qilsangiz Saved Messages ga tushadi"_q
				: u"1-martalik mediani saqlash o‘chirildi"_q);
		});

	// 2. Maxfiy Seyf & Himoya
	addSection(u"Maxfiy Seyf & Himoya"_q);

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Maxfiy Chatlar Seyfi (Ctrl+Shift+H)"_q),
		rpl::single(Studio::StealthModeEnabled()
			? u"Maxfiy"_q
			: u"%1 ta yashirin"_q.arg(Vault::HiddenPeerIds().size())),
		st::settingsButton,
		{ &st::menuIconLock }
	)->setClickedCallback([=] {
		Vault::ShowVaultBox(controller, false);
	});

	addToggle(
		u"Stealth Mode (seyf sonini yashirish)"_q,
		st::menuIconStealth,
		Studio::StealthModeEnabled(),
		[=](bool enabled) {
			Studio::SetStealthModeEnabled(enabled);
			controller->showToast(enabled
				? u"Stealth Mode yoqildi — yashirin chatlar soni berkitildi"_q
				: u"Stealth Mode o‘chirildi"_q);
		});

	addToggle(
		u"Seyf xabarlari (ixcham bildirishnoma)"_q,
		st::menuIconMarkUnread,
		Studio::VaultSubtleNotify(),
		[=](bool enabled) {
			Studio::SetVaultSubtleNotify(enabled);
			controller->showToast(enabled
				? u"Seyf chatlaridan matnsiz ixcham xabar ko‘rsatkichi yoqildi"_q
				: u"Seyf bildirishnomalari o‘chirildi"_q);
		});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(Vault::HasPin()
			? u"Seyf PIN kodini o‘zgartirish"_q
			: u"Seyf PIN kodini o‘rnatish"_q),
		rpl::single(Vault::HasPin() ? u"O‘rnatilgan"_q : u"Yo‘q"_q),
		st::settingsButton,
		{ &st::menuIconManage }
	)->setClickedCallback([=] {
		Vault::ShowSetPinBox(controller, [=] {
			controller->showToast(u"Maxfiy Seyf PIN kodi saqlandi"_q);
		});
	});

	addToggle(
		u"Skrinshot va ekran yozishdan himoya"_q,
		st::menuIconPermissions,
		Studio::ScreenshotProtectionEnabled(),
		[=](bool enabled) {
			Studio::SetScreenshotProtectionEnabled(enabled);
			controller->showToast(enabled
				? u"Ekran himoyasi yoqildi — skrinshotlarda oyna qora chiqadi"_q
				: u"Ekran himoyasi o‘chirildi"_q);
		});

	// 3. Ghost Rejim
	addSection(u"Ghost rejimi (ko‘rinmaslik)"_q);

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Barcha Ghost funksiyalari (1 bosishda)"_q),
		rpl::single(Studio::AnyGhostEnabled() ? u"Faol (o‘chirish)"_q : u"O‘chiq (yoqish)"_q),
		st::settingsButton,
		{ &st::menuIconStealth }
	)->setClickedCallback([=] {
		const auto next = !Studio::AnyGhostEnabled();
		Studio::SetAllGhostEnabled(next);
		controller->showToast(next
			? u"Barcha Ghost funksiyalari yoqildi"_q
			: u"Barcha Ghost funksiyalari o‘chirildi"_q);
		reopen();
	});

	addToggle(
		u"O‘qilganligini yashirish (ko‘k belgi ketmaydi)"_q,
		st::menuIconMarkUnread,
		Studio::GhostDontReadMessages(),
		[=](bool enabled) {
			Studio::SetGhostDontReadMessages(enabled);
			controller->showToast(enabled
				? u"O‘qilganligini yashirish yoqildi"_q
				: u"O‘qilganligini yashirish o‘chirildi"_q);
		});

	addToggle(
		u"Onlayn holatini yashirish (doimo offline)"_q,
		st::menuIconLock,
		Studio::GhostStayOffline(),
		[=](bool enabled) {
			Studio::SetGhostStayOffline(enabled);
			controller->showToast(enabled
				? u"Offline Ghost rejimi yoqildi — doimo offline"_q
				: u"Onlayn holati tiklandi"_q);
		});

	addToggle(
		u"«Yozmoqda...» va ovoz statusini yashirish"_q,
		st::menuIconEdit,
		Studio::GhostDontSendTyping(),
		[=](bool enabled) {
			Studio::SetGhostDontSendTyping(enabled);
		});

	addToggle(
		u"Hikoya (Story) ko‘rishlarini yashirish"_q,
		st::menuIconShowInChat,
		Studio::GhostHideStoryViews(),
		[=](bool enabled) {
			Studio::SetGhostHideStoryViews(enabled);
		});

	addToggle(
		u"Ghost Blur (chat nomlari va matnni xiralashtirish)"_q,
		st::menuIconArchive,
		Studio::GhostBlurEnabled(),
		[=](bool enabled) {
			Studio::SetGhostBlurEnabled(enabled);
			controller->showToast(enabled
				? u"Ghost Blur yoqildi — sichqoncha borguncha berkitiladi"_q
				: u"Ghost Blur o‘chirildi"_q);
		});

	// 4. Xabarlar, Tarjima va Qo'ng'iroqlar
	addSection(u"Xabarlar, Tarjima va Qo‘ng‘iroqlar"_q);

	addToggle(
		u"Muallifsiz yo‘naltirish (Forward without author)"_q,
		st::menuIconForward,
		Studio::ForwardWithoutAuthor(),
		[=](bool enabled) {
			Studio::SetForwardWithoutAuthor(enabled);
		});

	addToggle(
		u"Izohsiz yo‘naltirish (Forward without caption)"_q,
		st::menuIconTagRemove,
		Studio::ForwardWithoutCaption(),
		[=](bool enabled) {
			Studio::SetForwardWithoutCaption(enabled);
		});

	addToggle(
		u"Qo‘ng‘iroqdan oldin tasdiqlash so‘rash"_q,
		st::menuIconPhone,
		Studio::ConfirmBeforeCall(),
		[=](bool enabled) {
			Studio::SetConfirmBeforeCall(enabled);
		});

	addToggle(
		u"HD 1080p ekran ulashish va tiniq ovoz (sekin netda ham)"_q,
		st::menuIconNetwork,
		Studio::HdCallQuality(),
		[=](bool enabled) {
			Studio::SetHdCallQuality(enabled);
			controller->showToast(enabled
				? u"HD 1080p/1440p ekran ulashish va anti-chop ovoz yoqildi"_q
				: u"Standart qo‘ng‘iroq sifati yoqildi"_q);
		});

	addToggle(
		u"Vaqtni soniyalar bilan ko‘rsatish (14:25:09)"_q,
		st::menuIconTimer,
		Studio::ShowSecondsInTime(),
		[=](bool enabled) {
			Studio::SetShowSecondsInTime(enabled);
			RepaintAllWindows();
		});

	addToggle(
		u"Xabarlarni tarjima qilish tugmasi (Translate)"_q,
		st::menuIconTranslate,
		Core::App().settings().translateButtonEnabled(),
		[=](bool enabled) {
			Core::App().settings().setTranslateButtonEnabled(enabled);
			Core::App().saveSettingsDelayed();
		});

	using Quick = HistoryView::DoubleClickQuickAction;
	const auto currentQuick = Core::App().settings().chatQuickAction();
	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Xabarni ikki marta bosganda amal"_q),
		rpl::single(currentQuick == Quick::React
			? u"Reaksiya ❤️"_q
			: u"Javob berish (Reply)"_q),
		st::settingsButton,
		{ &st::menuIconReplace }
	)->setClickedCallback([=] {
		const auto next = (Core::App().settings().chatQuickAction() == Quick::React)
			? Quick::Reply
			: Quick::React;
		Core::App().settings().setChatQuickAction(next);
		Core::App().saveSettingsDelayed();
		controller->showToast(next == Quick::React
			? u"Ikki marta bosish: Reaksiya ❤️"_q
			: u"Ikki marta bosish: Javob berish (Reply)"_q);
		reopen();
	});

	// 5. Interfeys, Profil & Tarmoq
	addSection(u"Interfeys, Profil va Tarmoq"_q);

	addToggle(
		u"Profil va chatlarda ID raqamni ko‘rsatish"_q,
		st::menuIconInfo,
		base::options::lookup<bool>(Info::Profile::kOptionShowPeerIdBelowAbout).value(),
		[=](bool enabled) {
			base::options::lookup<bool>(Info::Profile::kOptionShowPeerIdBelowAbout).set(enabled);
			Core::App().saveSettingsDelayed();
		});

	addToggle(
		u"O‘qilmagan chatlarni ro‘yxat tepasida ko‘rsatish"_q,
		st::menuIconPin,
		base::options::lookup<bool>(Dialogs::kOptionDialogsUnreadOnTop).value(),
		[=](bool enabled) {
			base::options::lookup<bool>(Dialogs::kOptionDialogsUnreadOnTop).set(enabled);
			Core::App().saveSettingsDelayed();
		});

	addToggle(
		u"Keng xabar pufakchalari (ekran bo‘ylab)"_q,
		st::menuIconChatBubble,
		base::options::lookup<bool>(HistoryView::kOptionUnlimitedMessageWidth).value(),
		[=](bool enabled) {
			base::options::lookup<bool>(HistoryView::kOptionUnlimitedMessageWidth).set(enabled);
			Core::App().saveSettingsDelayed();
		});

	addToggle(
		u"Kam RAM rejimi (noutbuklar uchun xotirani tejash)"_q,
		st::menuIconManage,
		Studio::LowMemoryMode(),
		[=](bool enabled) {
			Studio::SetLowMemoryMode(enabled);
			controller->showToast(enabled
				? u"Kam RAM rejimi yoqildi — fon va kesh avtomatik tozalanadi"_q
				: u"Standart xotira rejimi yoqildi"_q);
		});

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"Xotirani hozir tozalash (RAM Trim)"_q),
		st::settingsButton,
		{ &st::menuIconRestore }
	)->setClickedCallback([=] {
		Studio::TrimMemoryNow(true);
		controller->showToast(u"Tezkor xotira (RAM) tozalandi"_q);
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"AeroGramProxy (Proksi serverlar)"_q),
		rpl::single(Core::App().settings().proxy().isEnabled()
			? u"Yoqilgan"_q
			: u"Sozlash"_q),
		st::settingsButton,
		{ &st::menuIconNetwork }
	)->setClickedCallback([=] {
		controller->window().show(
			ProxiesBoxController::CreateOwningBox(&controller->session().account()));
	});

	// 6. Akkauntlar, Ekotizim & Tiklash
	addSection(u"Akkauntlar, Ekotizim va Tiklash"_q);

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Cheksiz Akkauntlar"_q),
		rpl::single(u"%1 / %2 faol"_q.arg(accCount).arg(Main::Domain::kMaxAccounts)),
		st::settingsButton,
		{ &st::menuIconProfile }
	)->setClickedCallback([=] {
		controller->showToast(
			u"Cheksiz ko‘p akkaunt rejimi faol (%1 tagacha profil)"_q
				.arg(Main::Domain::kMaxAccounts));
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Alohida TV (46 ta jonli kanal)"_q),
		rpl::single(u"aerogram.website/tv"_q),
		st::settingsButton,
		{ &st::menuIconChannel }
	)->setClickedCallback([=] {
		File::OpenUrl(u"https://aerogram.website/tv/"_q);
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"AeroGram Yangilanishi"_q),
		rpl::single(u"v%1 (Tekshirish)"_q.arg(
			QLatin1String(Updates::kAeroReleaseVersion))),
		st::settingsButton,
		{ &st::menuIconDownload }
	)->setClickedCallback([=] {
		controller->showToast(u"Yangilanish tekshirilmoqda..."_q);
		Updates::CheckNow([=](bool available) {
			if (available) {
				Updates::ShowUpdateBox(controller);
			} else {
				const auto info = Updates::Current();
				controller->showToast(info.checked
					? u"Sizda eng so‘nggi AeroGram v%1 o‘rnatilgan"_q
						.arg(QLatin1String(Updates::kAeroReleaseVersion))
					: u"Yangilanish serveriga ulanib bo‘lmadi"_q);
			}
		});
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"AeroGram Rasmiy Sayt"_q),
		rpl::single(u"aerogram.website"_q),
		st::settingsButton,
		{ &st::menuIconShowInFolder }
	)->setClickedCallback([=] {
		File::OpenUrl(u"https://aerogram.website/desktop/"_q);
	});

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"Barcha AeroGram sozlamalarini tiklash"_q),
		st::settingsButton,
		{ &st::menuIconRestore }
	)->setClickedCallback([=] {
		controller->show(Ui::MakeConfirmBox({
			.text = rpl::single(u"AeroGram Settings ichidagi barcha maxsus funksiyalar asl holatiga qaytarilsinmi? (Seyf PIN kodi saqlanadi)"_q),
			.confirmed = [=](Fn<void()> &&close) {
				close();
				Studio::ResetAllSettings();
				controller->showToast(u"AeroGram sozlamalari asl holatiga qaytarildi"_q);
				reopen();
			},
		}));
	});

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

} // namespace

namespace Studio {

bool GhostBlurEnabled() {
	EnsureLoaded();
	return State().ghostBlur;
}

void SetGhostBlurEnabled(bool enabled) {
	SetBool(State().ghostBlur, enabled, RepaintAllWindows);
}

bool StealthModeEnabled() {
	EnsureLoaded();
	return State().stealthMode;
}

void SetStealthModeEnabled(bool enabled) {
	SetBool(State().stealthMode, enabled, Vault::NotifyChanged);
}

bool VaultSubtleNotify() {
	EnsureLoaded();
	return State().vaultSubtleNotify;
}

void SetVaultSubtleNotify(bool enabled) {
	SetBool(State().vaultSubtleNotify, enabled, Vault::NotifyChanged);
}

bool ScreenshotProtectionEnabled() {
	EnsureLoaded();
	return State().screenshotProtection;
}

void SetScreenshotProtectionEnabled(bool enabled) {
	SetBool(State().screenshotProtection, enabled, [=] {
		ScreenshotStream().fire_copy(enabled);
	});
}

rpl::producer<bool> ScreenshotProtectionValue() {
	return rpl::single(ScreenshotProtectionEnabled())
		| rpl::then(ScreenshotStream().events());
}

bool GhostDontReadMessages() {
	EnsureLoaded();
	return State().ghostDontRead;
}

void SetGhostDontReadMessages(bool enabled) {
	SetBool(State().ghostDontRead, enabled, [=] {
		if (!enabled) {
			RefreshActiveWindowReadState();
		}
	});
}

bool GhostDontSendTyping() {
	EnsureLoaded();
	return State().ghostDontSendTyping;
}

void SetGhostDontSendTyping(bool enabled) {
	SetBool(State().ghostDontSendTyping, enabled);
}

bool GhostStayOffline() {
	EnsureLoaded();
	return State().ghostStayOffline;
}

void SetGhostStayOffline(bool enabled) {
	SetBool(State().ghostStayOffline, enabled, [=] {
		SyncGhostOnlineStatus(enabled);
	});
}

bool GhostHideStoryViews() {
	EnsureLoaded();
	return State().ghostHideStoryViews;
}

void SetGhostHideStoryViews(bool enabled) {
	SetBool(State().ghostHideStoryViews, enabled);
}

bool AnyGhostEnabled() {
	EnsureLoaded();
	const auto &s = State();
	return s.ghostDontRead
		|| s.ghostDontSendTyping
		|| s.ghostStayOffline
		|| s.ghostHideStoryViews;
}

void SetAllGhostEnabled(bool enabled) {
	EnsureLoaded();
	auto &s = State();
	s.ghostDontRead = enabled;
	s.ghostDontSendTyping = enabled;
	s.ghostStayOffline = enabled;
	s.ghostHideStoryViews = enabled;
	SaveConfig();
	SyncGhostOnlineStatus(enabled);
	if (!enabled) {
		RefreshActiveWindowReadState();
	}
}

bool SaveDeletedMessages() {
	EnsureLoaded();
	return State().saveDeletedMessages;
}

void SetSaveDeletedMessages(bool enabled) {
	SetBool(State().saveDeletedMessages, enabled);
}

bool SaveEditHistory() {
	EnsureLoaded();
	return State().saveEditHistory;
}

void SetSaveEditHistory(bool enabled) {
	SetBool(State().saveEditHistory, enabled);
}

bool SaveOnceMedia() {
	EnsureLoaded();
	return State().saveOnceMedia;
}

void SetSaveOnceMedia(bool enabled) {
	SetBool(State().saveOnceMedia, enabled);
}

bool ForwardWithoutAuthor() {
	EnsureLoaded();
	return State().forwardWithoutAuthor;
}

void SetForwardWithoutAuthor(bool enabled) {
	SetBool(State().forwardWithoutAuthor, enabled);
}

bool ForwardWithoutCaption() {
	EnsureLoaded();
	return State().forwardWithoutCaption;
}

void SetForwardWithoutCaption(bool enabled) {
	SetBool(State().forwardWithoutCaption, enabled);
}

bool ConfirmBeforeCall() {
	EnsureLoaded();
	return State().confirmBeforeCall;
}

void SetConfirmBeforeCall(bool enabled) {
	SetBool(State().confirmBeforeCall, enabled);
}

bool ShowSecondsInTime() {
	EnsureLoaded();
	return State().showSecondsInTime;
}

void SetShowSecondsInTime(bool enabled) {
	SetBool(State().showSecondsInTime, enabled, RepaintAllWindows);
}

bool HdCallQuality() {
	EnsureLoaded();
	return State().hdCallQuality;
}

void SetHdCallQuality(bool enabled) {
	SetBool(State().hdCallQuality, enabled, [=] {
		tgcalls::SetAeroHdCallBoost(enabled);
	});
}

[[nodiscard]] int DefaultPixmapCacheLimitKb() {
	static const auto kDefault = QPixmapCache::cacheLimit();
	return kDefault;
}

bool LowMemoryMode() {
	EnsureLoaded();
	return State().lowMemoryMode;
}

void SetLowMemoryMode(bool enabled) {
	SetBool(State().lowMemoryMode, enabled, [=] {
		QPixmapCache::setCacheLimit(enabled ? 4096 : DefaultPixmapCacheLimitKb());
		if (enabled) {
			TrimMemoryNow(true);
		}
	});
}

void ApplyStartupOptimizations() {
	EnsureLoaded();
	(void)DefaultPixmapCacheLimitKb();
	tgcalls::SetAeroHdCallBoost(State().hdCallQuality);
	if (State().lowMemoryMode) {
		QPixmapCache::setCacheLimit(4096);
	}
}

void TrimMemoryNow([[maybe_unused]] bool aggressive) {
	if (aggressive || State().lowMemoryMode) {
		QPixmapCache::clear();
	}
}

void ResetAllSettings() {
	EnsureLoaded();
	auto &s = State();
	s.ghostBlur = false;
	s.stealthMode = false;
	s.vaultSubtleNotify = true;
	s.screenshotProtection = false;
	s.ghostDontRead = false;
	s.ghostDontSendTyping = false;
	s.ghostStayOffline = false;
	s.ghostHideStoryViews = false;
	s.saveDeletedMessages = true;
	s.saveEditHistory = true;
	s.saveOnceMedia = true;
	s.forwardWithoutAuthor = false;
	s.forwardWithoutCaption = false;
	s.confirmBeforeCall = false;
	s.showSecondsInTime = false;
	s.hdCallQuality = true;
	s.lowMemoryMode = false;
	s.dismissedUpdateTag.clear();
	SaveConfig();
	tgcalls::SetAeroHdCallBoost(true);
	QPixmapCache::setCacheLimit(DefaultPixmapCacheLimitKb());
	ScreenshotStream().fire_copy(false);
	SyncGhostOnlineStatus(false);
	RefreshActiveWindowReadState();
	Vault::NotifyChanged();
	RepaintAllWindows();
}

void ShowStudioBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(BuildStudioBox, controller));
}

} // namespace Studio

namespace Archive {

void RecordDeleted(not_null<const HistoryItem*> item) {
	EnsureArchiveLoaded();
	const auto id = item->fullId();
	const auto key = MsgKey{ id.peer.value, id.msg.bare };
	auto &a = ArchiveData();
	const auto inserted = a.deletedKeys.emplace(key).second;
	if (!inserted) {
		return;
	}
	const auto peer = item->history()->peer;
	const auto chatName = peer->isSelf()
		? tr::lng_saved_messages(tr::now)
		: peer->name();
	const auto senderName = item->from()->name();
	const auto timeText = base::unixtime::parse(item->date())
		.toString(u"dd.MM.yyyy HH:mm:ss"_q);
	auto text = StripEditMarker(item->originalText().text);
	if (text.isEmpty()) {
		text = item->notificationText().text;
	}
	a.deletedEntries.push_back(DeletedEntry{
		.peerId = id.peer.value,
		.msgId = id.msg.bare,
		.chatName = chatName,
		.senderName = senderName,
		.timeText = timeText,
		.text = text,
	});
	if (int(a.deletedEntries.size()) > kMaxArchiveEntries) {
		const auto excess = int(a.deletedEntries.size()) - kMaxArchiveEntries;
		a.deletedEntries.erase(a.deletedEntries.begin(), a.deletedEntries.begin() + excess);
	}
	SaveArchive();
}

bool IsDeleted(FullMsgId id) {
	EnsureArchiveLoaded();
	return ArchiveData().deletedKeys.contains(MsgKey{ id.peer.value, id.msg.bare });
}

void MarkOnceSaved(FullMsgId id) {
	EnsureArchiveLoaded();
	ArchiveData().onceSavedKeys.emplace(MsgKey{ id.peer.value, id.msg.bare });
}

bool IsOnceSaved(FullMsgId id) {
	EnsureArchiveLoaded();
	return ArchiveData().onceSavedKeys.contains(MsgKey{ id.peer.value, id.msg.bare });
}

void RecordEdit(
		not_null<const HistoryItem*> item,
		const QString &oldRawText,
		TextWithEntities &newText) {
	EnsureArchiveLoaded();
	const auto oldClean = StripEditMarker(oldRawText);
	const auto newClean = StripEditMarker(newText.text);
	if (oldClean.isEmpty() || newClean.isEmpty() || oldClean == newClean) {
		return;
	}
	const auto id = item->fullId();
	const auto key = MsgKey{ id.peer.value, id.msg.bare };
	auto &a = ArchiveData();
	auto &versions = a.editVersions[key];
	if (versions.empty() || versions.back() != oldClean) {
		versions.push_back(oldClean);
		if (int(versions.size()) > 10) {
			versions.erase(versions.begin());
		}
	}

	const auto peer = item->history()->peer;
	const auto chatName = peer->isSelf()
		? tr::lng_saved_messages(tr::now)
		: peer->name();
	const auto senderName = item->from()->name();
	const auto timeText = base::unixtime::parse(base::unixtime::now())
		.toString(u"dd.MM.yyyy HH:mm:ss"_q);
	a.editEntries.push_back(EditEntry{
		.peerId = id.peer.value,
		.msgId = id.msg.bare,
		.chatName = chatName,
		.senderName = senderName,
		.timeText = timeText,
		.oldText = oldClean,
		.newText = newClean,
	});
	if (int(a.editEntries.size()) > kMaxArchiveEntries) {
		const auto excess = int(a.editEntries.size()) - kMaxArchiveEntries;
		a.editEntries.erase(a.editEntries.begin(), a.editEntries.begin() + excess);
	}
	SaveArchive();

	auto footer = EditHistoryMarker() + u"lar ───"_q;
	for (int i = 0; i < int(versions.size()); ++i) {
		footer += u"\n%1) %2"_q.arg(i + 1).arg(versions[i]);
	}
	newText.text += footer;
}

void ShowDeletedBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(BuildDeletedBox, controller));
}

void ShowEditsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(BuildEditsBox, controller));
}

namespace {

[[nodiscard]] QString AeroOnceTempDir() {
	return cWorkingDir() + u"tdata/aero_once"_q;
}

void PruneOnceTempDir() {
	const auto dirPath = AeroOnceTempDir();
	QDir dir(dirPath);
	if (!dir.exists()) {
		return;
	}
	const auto now = QDateTime::currentDateTimeUtc();
	const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	for (const auto &info : entries) {
		if (info.lastModified().toUTC().secsTo(now) > 86400) {
			QFile::remove(info.absoluteFilePath());
		}
	}
}

[[nodiscard]] QString SanitizeExtension(const QString &rawExt) {
	QString clean;
	for (const auto &ch : rawExt.trimmed().toLower()) {
		if ((ch >= QChar('a') && ch <= QChar('z'))
			|| (ch >= QChar('0') && ch <= QChar('9'))) {
			clean.append(ch);
			if (clean.size() >= 10) {
				break;
			}
		}
	}
	return clean;
}

[[nodiscard]] QString BuildOnceTempPath(
		not_null<DocumentData*> document,
		FullMsgId id) {
	QDir().mkpath(AeroOnceTempDir());
	PruneOnceTempDir();
	auto ext = SanitizeExtension(QFileInfo(document->filename()).suffix());
	if (ext.isEmpty() && !document->mimeString().isEmpty()) {
		const auto patterns = Core::MimeTypeForName(
			document->mimeString()).globPatterns();
		if (!patterns.isEmpty()) {
			auto pat = patterns.front();
			pat.replace('*', QString());
			if (pat.startsWith(u'.')) {
				pat = pat.mid(1);
			}
			ext = SanitizeExtension(pat);
		}
	}
	if (ext.isEmpty()) {
		if (document->isVideoMessage()
			|| document->isVideoFile()
			|| document->isAnimation()) {
			ext = u"mp4"_q;
		} else if (document->isVoiceMessage()) {
			ext = u"ogg"_q;
		} else {
			ext = u"bin"_q;
		}
	}
	const auto stamp = QDateTime::currentMSecsSinceEpoch();
	return u"%1/once_%2_%3.%4"_q
		.arg(AeroOnceTempDir())
		.arg(id.msg.bare)
		.arg(stamp)
		.arg(ext);
}

[[nodiscard]] Api::SendAction MakeSavedSendAction(
		not_null<Main::Session*> session) {
	const auto savedHistory = session->data().history(session->user());
	auto action = Api::SendAction(savedHistory);
	action.clearDraft = false;
	return action;
}

void SendTextToSavedMessages(
		not_null<Main::Session*> session,
		const QString &text) {
	auto message = Api::MessageToSend(MakeSavedSendAction(session));
	message.textWithTags = TextWithTags{ text, {} };
	session->api().sendMessage(std::move(message));
}

[[nodiscard]] bool SendLoadedPhotoToSaved(
		not_null<Main::Session*> session,
		const std::shared_ptr<Data::PhotoMedia> &view,
		const QString &mediaCaption,
		const QString &overflowText) {
	if (!view || !view->loaded()) {
		return false;
	}
	auto image = QImage();
	auto bytes = QByteArray();
	if (const auto large = view->image(Data::PhotoSize::Large)) {
		image = large->original();
		bytes = view->imageBytes(Data::PhotoSize::Large);
	} else if (const auto thumb = view->image(Data::PhotoSize::Thumbnail)) {
		image = thumb->original();
		bytes = view->imageBytes(Data::PhotoSize::Thumbnail);
	}
	if (image.isNull() && !bytes.isEmpty()) {
		image.loadFromData(bytes);
	}
	if (image.isNull()) {
		return false;
	}
	auto list = Storage::PrepareMediaFromImage(
		std::move(image),
		std::move(bytes),
		st::sendMediaPreviewSize);
	if (list.files.empty()) {
		return false;
	}
	list.files.front().caption = TextWithTags{ mediaCaption, {} };
	session->api().sendFiles(
		std::move(list),
		SendMediaType::Photo,
		nullptr,
		MakeSavedSendAction(session));
	if (!overflowText.isEmpty()) {
		SendTextToSavedMessages(session, overflowText);
	}
	return true;
}

[[nodiscard]] bool SendLoadedDocumentToSaved(
		not_null<Main::Session*> session,
		not_null<DocumentData*> document,
		const QString &preparedTempPath,
		const std::shared_ptr<Data::DocumentMedia> &view,
		const QString &fullCaption,
		const QString &mediaCaption,
		const QString &overflowText,
		FullMsgId originId) {
	const auto cachedPath = document->filepath(true);
	const auto hasCachedPath = !cachedPath.isEmpty()
		&& QFileInfo::exists(cachedPath)
		&& QFileInfo(cachedPath).size() > 0;
	const auto hasTempPath = !preparedTempPath.isEmpty()
		&& QFileInfo::exists(preparedTempPath)
		&& QFileInfo(preparedTempPath).size() > 0;
	const auto hasBytes = (view && view->loaded(true) && !view->bytes().isEmpty());

	if (!hasCachedPath && !hasTempPath && !hasBytes) {
		return false;
	}

	if (document->isVoiceMessage() || document->isVideoMessage()) {
		auto bytes = hasBytes ? view->bytes() : QByteArray();
		if (bytes.isEmpty()) {
			const auto sourcePath = hasTempPath ? preparedTempPath : cachedPath;
			QFile f(sourcePath);
			if (f.open(QIODevice::ReadOnly)) {
				bytes = f.readAll();
			}
		}
		if (bytes.isEmpty()) {
			return false;
		}
		SendTextToSavedMessages(session, fullCaption);
		const auto voice = document->voice();
		session->api().sendVoiceMessage(
			bytes,
			voice ? voice->waveform : VoiceWaveform(),
			document->duration(),
			document->isVideoMessage(),
			nullptr,
			MakeSavedSendAction(session));
		return true;
	}

	auto uploadPath = hasTempPath
		? preparedTempPath
		: BuildOnceTempPath(document, originId);
	if (!hasTempPath) {
		if (hasCachedPath) {
			QFile::remove(uploadPath);
			if (!QFile::copy(cachedPath, uploadPath)) {
				uploadPath = cachedPath;
			}
		} else if (hasBytes) {
			QFile f(uploadPath);
			if (!f.open(QIODevice::WriteOnly)
				|| f.write(view->bytes()) != view->bytes().size()
				|| !f.flush()) {
				return false;
			}
		}
	}

	auto list = Storage::PrepareMediaList(
		QStringList{ uploadPath },
		st::sendMediaPreviewSize,
		session->premium());
	if (list.error != Ui::PreparedList::Error::None || list.files.empty()) {
		return false;
	}
	list.files.front().caption = TextWithTags{ mediaCaption, {} };
	const auto fileType = list.files.front().type;
	const auto sendType = document->sticker()
		? SendMediaType::File
		: (document->isVideoFile()
			|| document->isAnimation()
			|| fileType == Ui::PreparedFile::Type::Video
			|| fileType == Ui::PreparedFile::Type::Photo)
		? SendMediaType::Photo
		: SendMediaType::File;
	session->api().sendFiles(
		std::move(list),
		sendType,
		nullptr,
		MakeSavedSendAction(session));
	if (!overflowText.isEmpty()) {
		SendTextToSavedMessages(session, overflowText);
	}
	return true;
}

} // namespace

void SaveItemToSavedMessages(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item) {
	const auto session = &controller->session();
	const auto itemId = item->fullId();
	const auto chatPeer = item->history()->peer;
	const auto original = item->originalSender();
	const auto senderPeer = original
		? not_null<PeerData*>(original)
		: item->author();
	const auto bareId = uint64(peerToBareMTPInt(senderPeer->id).v);
	const auto rawName = senderPeer->name().trimmed();
	const auto senderName = rawName.isEmpty()
		? QString::number(bareId)
		: rawName;
	const auto username = senderPeer->username().trimmed();
	const auto senderHandle = username.isEmpty()
		? (senderName + u" (ID: %1)"_q.arg(bareId))
		: (senderName + u" (@%1)"_q.arg(username));
	const auto chatName = chatPeer->isSelf()
		? tr::lng_saved_messages(tr::now)
		: chatPeer->name().trimmed();
	const auto chatUsername = chatPeer->username().trimmed();
	const auto chatDisplay = (!chatPeer->isUser() && !chatPeer->isSelf() && !chatName.isEmpty())
		? (chatUsername.isEmpty()
			? chatName
			: (chatName + u" (@%1)"_q.arg(chatUsername)))
		: QString();

	const auto media = item->media();
	const auto isOnce = (media && media->ttlSeconds() > 0);
	if (isOnce) {
		MarkOnceSaved(itemId);
		session->data().notifyItemDataChange(item);
		session->data().requestItemViewRefresh(item);
	}

	auto headerLines = QStringList();
	headerLines.push_back(isOnce
		? u"🔒 1-martalik xabar saqlandi"_q
		: u"💾 Saqlangan xabar (AeroGram)"_q);
	headerLines.push_back(u"👤 Kimdan: %1"_q.arg(senderHandle));
	if (!chatDisplay.isEmpty()) {
		headerLines.push_back(u"💬 Chat: %1"_q.arg(chatDisplay));
	}
	if (!username.isEmpty() && bareId > 0) {
		headerLines.push_back(u"🆔 ID: %1"_q.arg(bareId));
	}
	const auto origText = StripEditMarker(item->originalText().text).trimmed();
	const auto headerOnly = headerLines.join(u"\n"_q);
	const auto fullCaption = origText.isEmpty()
		? headerOnly
		: (headerOnly + u"\n\n📝 Matn / Izoh:\n"_q + origText);
	const auto mediaCaption = (fullCaption.size() <= 1000)
		? fullCaption
		: headerOnly;
	const auto overflowText = (fullCaption.size() > 1000 && !origText.isEmpty())
		? (u"📝 Matn / Izoh:\n"_q + origText)
		: QString();

	if (media) {
		if (const auto photo = media->photo(); photo && !photo->isNull()) {
			const auto photoId = photo->id;
			const auto view = photo->createMediaView();
			if (view && view->loaded()
				&& SendLoadedPhotoToSaved(session, view, mediaCaption, overflowText)) {
				controller->showToast(
					u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
				return;
			}
			photo->load(itemId, LoadFromCloudOrLocal, true);
			if (const auto afterView = photo->createMediaView();
				afterView && afterView->loaded()
				&& SendLoadedPhotoToSaved(session, afterView, mediaCaption, overflowText)) {
				controller->showToast(
					u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
				return;
			}
			controller->showToast(
				u"⏳ Rasm yuklanmoqda, tugagach Saved Messages ga tushadi..."_q);
			const auto life = std::make_shared<rpl::lifetime>();
			const auto handled = std::make_shared<bool>(false);
			const auto weakCtrl = base::make_weak(controller);
			const auto weakSession = base::make_weak(session);
			session->downloaderTaskFinished() | rpl::on_next([=, viewKeep = view] {
				if (*handled) {
					return;
				}
				const auto s = weakSession.get();
				if (!s) {
					*handled = true;
					return;
				}
				const auto currentPhoto = s->data().photo(photoId);
				const auto currentView = currentPhoto->createMediaView();
				const auto activeView = (currentView && currentView->loaded())
					? currentView
					: viewKeep;
				if (!activeView || !activeView->loaded()) {
					if (!currentPhoto->loading()) {
						*handled = true;
						if (const auto ctrl = weakCtrl.get()) {
							ctrl->showToast(u"⚠️ Rasmni yuklab bo‘lmadi"_q);
						}
						crl::on_main(s, [life] { life->destroy(); });
					}
					return;
				}
				*handled = true;
				if (SendLoadedPhotoToSaved(s, activeView, mediaCaption, overflowText)) {
					if (const auto ctrl = weakCtrl.get()) {
						ctrl->showToast(
							u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
					}
				}
				crl::on_main(s, [life] { life->destroy(); });
			}, *life);
			return;
		}

		if (const auto doc = media->document(); doc && !doc->isNull()) {
			const auto docId = doc->id;
			const auto docView = doc->createMediaView();
			if (SendLoadedDocumentToSaved(
					session,
					doc,
					QString(),
					docView,
					fullCaption,
					mediaCaption,
					overflowText,
					itemId)) {
				controller->showToast(
					u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
				return;
			}
			const auto tempPath = BuildOnceTempPath(doc, itemId);
			doc->save(itemId, tempPath, LoadFromCloudOrLocal, true);
			const auto afterView = doc->createMediaView();
			if (SendLoadedDocumentToSaved(
					session,
					doc,
					tempPath,
					afterView ? afterView : docView,
					fullCaption,
					mediaCaption,
					overflowText,
					itemId)) {
				controller->showToast(
					u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
				return;
			}
			controller->showToast(
				u"⏳ Media yuklanmoqda, tugagach Saved Messages ga tushadi..."_q);
			const auto life = std::make_shared<rpl::lifetime>();
			const auto handled = std::make_shared<bool>(false);
			const auto weakCtrl = base::make_weak(controller);
			const auto weakSession = base::make_weak(session);
			session->downloaderTaskFinished() | rpl::on_next([=, viewKeep = docView] {
				if (*handled) {
					return;
				}
				const auto s = weakSession.get();
				if (!s) {
					*handled = true;
					return;
				}
				const auto currentDoc = s->data().document(docId);
				const auto currentView = currentDoc->createMediaView();
				const auto activeView = (currentView && currentView->loaded(true))
					? currentView
					: viewKeep;
				if (SendLoadedDocumentToSaved(
						s,
						currentDoc,
						tempPath,
						activeView,
						fullCaption,
						mediaCaption,
						overflowText,
						itemId)) {
					*handled = true;
					if (const auto ctrl = weakCtrl.get()) {
						ctrl->showToast(
							u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
					}
					crl::on_main(s, [life] { life->destroy(); });
					return;
				}
				if (!currentDoc->loading()) {
					*handled = true;
					if (const auto ctrl = weakCtrl.get()) {
						ctrl->showToast(u"⚠️ Mediani yuklab bo‘lmadi"_q);
					}
					crl::on_main(s, [life] { life->destroy(); });
				}
			}, *life);
			return;
		}
	}

	const auto textToSave = origText.isEmpty()
		? (fullCaption + u"\n\nℹ️ (Media/xabar matnsiz)"_q)
		: fullCaption;
	SendTextToSavedMessages(session, textToSave);
	controller->showToast(
		u"💾 Saved Messages ga saqlandi (%1)"_q.arg(senderHandle));
}

} // namespace Archive

namespace Vault {

rpl::event_stream<> &VaultChanges() {
	static rpl::event_stream<> instance;
	return instance;
}

bool HasPin() {
	EnsureLoaded();
	return !State().pinHash.isEmpty();
}

bool MatchesPin(const QString &query) {
	EnsureLoaded();
	if (State().pinHash.isEmpty()) {
		return false;
	}
	return HashPin(query) == State().pinHash;
}

bool IsHidden(uint64 peerId) {
	EnsureLoaded();
	return State().hiddenPeers.contains(peerId);
}

std::vector<uint64> HiddenPeerIds() {
	EnsureLoaded();
	return std::vector<uint64>(
		State().hiddenPeers.begin(),
		State().hiddenPeers.end());
}

UnreadSummary CollectUnreadSummary(not_null<Main::Session*> session) {
	EnsureLoaded();
	auto result = UnreadSummary();
	int64 latestDate = -1;
	for (const auto rawId : State().hiddenPeers) {
		const auto history = session->data().historyLoaded(PeerId(rawId));
		if (!history) {
			continue;
		}
		const auto unread = history->unreadCount();
		const auto mark = history->unreadMark();
		if (unread <= 0 && !mark) {
			continue;
		}
		++result.unreadChats;
		result.totalUnread += (unread > 0) ? unread : 1;

		const auto last = history->lastMessage();
		const auto date = last ? int64(last->date()) : int64(0);
		if (date >= latestDate) {
			latestDate = date;
			const auto peer = history->peer;
			const auto chatName = peer->isSelf()
				? tr::lng_saved_messages(tr::now)
				: (peer->shortName().isEmpty()
					? peer->name()
					: peer->shortName());
			auto senderLabel = chatName;
			if (last
				&& !last->out()
				&& last->from()
				&& last->from() != peer
				&& !peer->isBroadcast()) {
				const auto fromName = last->from()->shortName().isEmpty()
					? last->from()->name()
					: last->from()->shortName();
				if (!fromName.isEmpty()) {
					senderLabel = u"%1 · %2"_q.arg(fromName, chatName);
				}
			}
			result.latestSender = senderLabel.isEmpty()
				? u"Chat #%1"_q.arg(rawId)
				: senderLabel;
			result.latestPeerId = rawId;
		}
	}
	return result;
}

QString CompactUnreadText(const UnreadSummary &summary, bool stealth) {
	if (!summary.unreadChats) {
		return QString();
	}
	if (stealth) {
		return (summary.unreadChats > 1)
			? u"• %1 (+%2)"_q.arg(summary.latestSender).arg(summary.unreadChats - 1)
			: u"• %1"_q.arg(summary.latestSender);
	}
	const auto lockPrefix = QString::fromUtf8("\xF0\x9F\x94\x92 ");
	return (summary.unreadChats > 1)
		? u"%1%2 (+%3)"_q.arg(lockPrefix, summary.latestSender).arg(summary.unreadChats - 1)
		: u"%1%2"_q.arg(lockPrefix, summary.latestSender);
}

QString FormatNotificationSender(not_null<HistoryItem*> item) {
	const auto peer = item->history()->peer;
	const auto chatName = peer->isSelf()
		? tr::lng_saved_messages(tr::now)
		: peer->name();
	auto label = chatName;
	if (!item->out()
		&& item->from()
		&& item->from() != peer
		&& !peer->isBroadcast()) {
		const auto fromName = item->from()->shortName().isEmpty()
			? item->from()->name()
			: item->from()->shortName();
		if (!fromName.isEmpty()) {
			label = u"%1 · %2"_q.arg(fromName, chatName);
		}
	}
	return Studio::StealthModeEnabled()
		? label
		: (QString::fromUtf8("\xF0\x9F\x94\x92 ") + label);
}

rpl::producer<> Changed() {
	return VaultChanges().events();
}

void NotifyChanged() {
	VaultChanges().fire({});
}

void ToggleHidden(
		not_null<Window::SessionController*> controller,
		not_null<History*> history) {
	EnsureLoaded();
	const auto rawId = history->peer->id.value;
	if (State().hiddenPeers.contains(rawId)) {
		State().hiddenPeers.remove(rawId);
		SaveConfig();
		history->updateChatListExistence();
		Vault::NotifyChanged();
		controller->showToast(u"Chat umumiy ro‘yxatga qaytarildi"_q);
		return;
	}
	const auto doHide = [=] {
		EnsureLoaded();
		State().hiddenPeers.emplace(rawId);
		SaveConfig();
		history->updateChatListExistence();
		if (controller->activeChatCurrent().history() == history) {
			controller->clearSectionStack();
		}
		Vault::NotifyChanged();
		controller->showToast(
			u"Chat Maxfiy Seyfga yashirildi — Qidiruvga PIN yozing yoki Ctrl+Shift+H bosing"_q);
	};
	if (!HasPin()) {
		ShowSetPinBox(controller, doHide);
	} else {
		doHide();
	}
}

void ShowVaultBox(
		not_null<Window::SessionController*> controller,
		bool verified) {
	EnsureLoaded();
	if (!HasPin()) {
		ShowSetPinBox(controller, [=] {
			controller->show(Box(BuildVaultBox, controller));
		});
		return;
	}
	if (!verified) {
		controller->show(Box(VerifyPinBox, [=] {
			controller->show(Box(BuildVaultBox, controller));
		}));
		return;
	}
	controller->show(Box(BuildVaultBox, controller));
}

void ShowSetPinBox(
		not_null<Window::SessionController*> controller,
		Fn<void()> onDone) {
	controller->show(Box(SetPinBox, std::move(onDone)));
}

} // namespace Vault

namespace Updates {
namespace {

struct UpdateData {
	bool started = false;
	ReleaseInfo info;
	rpl::event_stream<> changed;
	std::vector<Fn<void(bool)>> pendingCallbacks;
};

UpdateData &Data() {
	static UpdateData d;
	return d;
}

QNetworkAccessManager *Network() {
	static auto *manager = new QNetworkAccessManager();
	return manager;
}

[[nodiscard]] std::array<int, 3> ParseVersion(const QString &raw) {
	auto clean = raw.trimmed();
	if (clean.startsWith(u'v') || clean.startsWith(u'V')) {
		clean = clean.mid(1);
	}
	const auto dash = clean.indexOf(u'-');
	if (dash >= 0) {
		clean = clean.left(dash);
	}
	const auto parts = clean.split(u'.');
	return {
		parts.size() > 0 ? parts[0].toInt() : 0,
		parts.size() > 1 ? parts[1].toInt() : 0,
		parts.size() > 2 ? parts[2].toInt() : 0,
	};
}

[[nodiscard]] bool IsNewerVersion(const QString &remoteTag) {
	return ParseVersion(remoteTag)
		> ParseVersion(QLatin1String(kAeroReleaseVersion));
}

[[nodiscard]] QString FormatSizeMb(qint64 bytes) {
	if (bytes <= 0) {
		return QString();
	}
	return u"%1 MB"_q.arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

void NotifyWaiters(bool available) {
	auto cbs = std::move(Data().pendingCallbacks);
	Data().pendingCallbacks.clear();
	for (const auto &cb : cbs) {
		if (cb) {
			cb(available);
		}
	}
}

} // namespace

void Start() {
	auto &d = Data();
	if (d.started) {
		return;
	}
	d.started = true;
	QTimer::singleShot(3500, Network(), [] {
		CheckNow(nullptr);
	});
}

void CheckNow(Fn<void(bool available)> onDone) {
	auto &d = Data();
	if (onDone) {
		d.pendingCallbacks.push_back(std::move(onDone));
	}
	if (d.info.checking) {
		return;
	}
	d.info.checking = true;

	QNetworkRequest req(QUrl(
		u"https://api.github.com/repos/Bauntyme/AeroGram/releases/latest"_q));
	req.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	req.setTransferTimeout(15000);
	req.setHeader(
		QNetworkRequest::UserAgentHeader,
		u"AeroGram-Desktop/%1"_q.arg(QLatin1String(kAeroReleaseVersion)));
	req.setRawHeader("Accept", "application/vnd.github+json");

	auto *reply = Network()->get(req);
	QObject::connect(reply, &QNetworkReply::finished, Network(), [reply] {
		reply->deleteLater();
		auto &d = Data();
		d.info.checking = false;

		if (reply->error() != QNetworkReply::NoError) {
			NotifyWaiters(d.info.available);
			return;
		}
		const auto doc = QJsonDocument::fromJson(reply->readAll());
		if (!doc.isObject()) {
			NotifyWaiters(d.info.available);
			return;
		}
		const auto obj = doc.object();
		const auto tag = obj.value(u"tag_name"_q).toString().trimmed();
		const auto htmlUrl = obj.value(u"html_url"_q).toString().trimmed();
		const auto notes = obj.value(u"body"_q).toString().trimmed();

		QString setupUrl;
		qint64 setupSize = 0;
		QString fallbackUrl;
		qint64 fallbackSize = 0;
		const auto assets = obj.value(u"assets"_q).toArray();
		for (const auto &item : assets) {
			const auto a = item.toObject();
			const auto name = a.value(u"name"_q).toString();
			const auto url = a.value(u"browser_download_url"_q).toString();
			const auto sz = qint64(a.value(u"size"_q).toDouble(0));
			if (url.isEmpty()) {
				continue;
			}
			if (name.endsWith(u".exe"_q, Qt::CaseInsensitive)) {
				if (setupUrl.isEmpty()
					|| name.contains(u"Setup"_q, Qt::CaseInsensitive)) {
					setupUrl = url;
					setupSize = sz;
				}
			} else if (name.endsWith(u".zip"_q, Qt::CaseInsensitive)
				&& (name.contains(u"Desktop"_q, Qt::CaseInsensitive)
					|| name.contains(u"win"_q, Qt::CaseInsensitive))) {
				fallbackUrl = url;
				fallbackSize = sz;
			}
		}

		const auto chosenUrl = !setupUrl.isEmpty() ? setupUrl : fallbackUrl;
		const auto chosenSize = !setupUrl.isEmpty() ? setupSize : fallbackSize;

		EnsureLoaded();
		d.info.checked = true;
		d.info.tag = tag;
		d.info.notes = notes;
		d.info.downloadUrl = chosenUrl;
		d.info.htmlUrl = htmlUrl.isEmpty()
			? u"https://github.com/Bauntyme/AeroGram/releases/latest"_q
			: htmlUrl;
		d.info.sizeBytes = chosenSize;
		d.info.available = !tag.isEmpty()
			&& !chosenUrl.isEmpty()
			&& IsNewerVersion(tag);
		d.info.dismissed = d.info.available
			&& !State().dismissedUpdateTag.isEmpty()
			&& (State().dismissedUpdateTag == tag);

		d.changed.fire({});
		NotifyWaiters(d.info.available);
	});
}

ReleaseInfo Current() {
	return Data().info;
}

void DismissCurrent() {
	auto &d = Data();
	if (!d.info.tag.isEmpty()) {
		EnsureLoaded();
		State().dismissedUpdateTag = d.info.tag;
		SaveConfig();
		d.info.dismissed = true;
	}
	d.changed.fire({});
}

rpl::producer<> Changed() {
	return Data().changed.events();
}

void ShowUpdateBox(not_null<Window::SessionController*> controller) {
	const auto info = Current();
	if (!info.available) {
		return;
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"AeroGram %1 mavjud"_q.arg(info.tag)));
		box->setWidth(st::boxWidth);
		box->addTopButton(st::boxTitleClose, [=] {
			box->closeBox();
		});

		const auto sizeText = FormatSizeMb(info.sizeBytes);
		auto header = u"Yangi versiya chiqdi: v%1 → %2"_q
			.arg(QLatin1String(kAeroReleaseVersion))
			.arg(info.tag);
		if (!sizeText.isEmpty()) {
			header += u" (%1)"_q.arg(sizeText);
		}
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			header,
			st::boxLabel));

		auto cleanNotes = info.notes;
		cleanNotes.replace(u"\r\n"_q, u"\n"_q);
		if (cleanNotes.size() > 600) {
			cleanNotes = cleanNotes.left(597).trimmed() + u"..."_q;
		}
		if (!cleanNotes.isEmpty()) {
			Ui::AddSkip(box->verticalLayout());
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				cleanNotes,
				st::boxDividerLabel));
		}

		Ui::AddSkip(box->verticalLayout());
		const auto statusLabel = box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Yuklab olish ixtiyoriy — xohlasangiz hozir yangilang yoki X / Keyinroq orqali yoping."_q,
			st::boxLabel));

		struct DlState {
			bool busy = false;
			QPointer<QNetworkReply> reply;
			std::shared_ptr<QFile> file;
			QString destPath;
			rpl::variable<QString> btnText = u"Yuklab olish"_q;
		};
		const auto dl = box->lifetime().make_state<DlState>();
		box->lifetime().add([dl] {
			if (dl->reply) {
				QObject::disconnect(dl->reply, nullptr, nullptr, nullptr);
				dl->reply->abort();
				dl->reply->deleteLater();
				dl->reply = nullptr;
			}
			if (dl->file && dl->file->isOpen()) {
				dl->file->close();
				if (!dl->destPath.isEmpty()) {
					QFile::remove(dl->destPath);
				}
			}
		});

		const auto weakBox = base::make_weak(box);
		box->addButton(dl->btnText.value(), [=] {
			if (dl->busy) {
				return;
			}
			if (!info.downloadUrl.endsWith(u".exe"_q, Qt::CaseInsensitive)) {
				File::OpenUrl(info.htmlUrl);
				if (const auto strong = weakBox.get()) {
					strong->closeBox();
				}
				return;
			}
			dl->busy = true;
			dl->btnText = u"Yuklanmoqda..."_q;
			statusLabel->setText(u"Serverga ulanmoqda..."_q);

			QString safeTag;
			for (const auto ch : info.tag) {
				if (ch.isLetterOrNumber() || ch == u'.' || ch == u'_' || ch == u'-') {
					safeTag += ch;
				}
			}
			if (safeTag.isEmpty()) {
				safeTag = u"latest"_q;
			}
			const auto destPath = QStandardPaths::writableLocation(
				QStandardPaths::TempLocation)
				+ u"/AeroGram-Setup-%1.exe"_q.arg(safeTag);
			dl->destPath = destPath;
			auto file = std::make_shared<QFile>(destPath);
			dl->file = file;
			if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				dl->busy = false;
				dl->file = nullptr;
				dl->btnText = u"Brauzerda ochish"_q;
				statusLabel->setText(u"Vaqtinchalik fayl ochilmadi."_q);
				File::OpenUrl(info.htmlUrl);
				return;
			}

			QNetworkRequest req((QUrl(info.downloadUrl)));
			req.setAttribute(
				QNetworkRequest::RedirectPolicyAttribute,
				QNetworkRequest::NoLessSafeRedirectPolicy);
			req.setTransferTimeout(60000);
			req.setHeader(
				QNetworkRequest::UserAgentHeader,
				u"AeroGram-Desktop/%1"_q.arg(QLatin1String(kAeroReleaseVersion)));

			auto *reply = Network()->get(req);
			dl->reply = reply;

			QObject::connect(reply, &QNetworkReply::readyRead, statusLabel, [reply, file] {
				if (file->isOpen()) {
					file->write(reply->readAll());
				}
			});
			QObject::connect(
				reply,
				&QNetworkReply::downloadProgress,
				statusLabel,
				[statusLabel, dl](qint64 got, qint64 total) {
					const auto gotMb = double(got) / (1024.0 * 1024.0);
					if (total > 0) {
						const auto pct = int((got * 100) / total);
						const auto totMb = double(total) / (1024.0 * 1024.0);
						dl->btnText = u"Yuklanmoqda %1%"_q.arg(pct);
						statusLabel->setText(u"Yuklanmoqda: %1% (%2 / %3 MB)"_q
							.arg(pct)
							.arg(gotMb, 0, 'f', 1)
							.arg(totMb, 0, 'f', 1));
					} else {
						statusLabel->setText(u"Yuklanmoqda: %1 MB"_q
							.arg(gotMb, 0, 'f', 1));
					}
				});
			QObject::connect(
				reply,
				&QNetworkReply::finished,
				statusLabel,
				[reply, file, destPath, statusLabel, dl, weakBox, info] {
					reply->deleteLater();
					dl->reply = nullptr;
					if (file->isOpen()) {
						file->write(reply->readAll());
						file->flush();
						file->close();
					}
					if (reply->error() != QNetworkReply::NoError
						|| QFileInfo(destPath).size() < 1024 * 1024) {
						QFile::remove(destPath);
						dl->busy = false;
						dl->btnText = u"Saytdan ochish"_q;
						statusLabel->setText(u"Yuklashda xatolik — brauzerdan yuklab olishingiz mumkin."_q);
						File::OpenUrl(info.htmlUrl);
						return;
					}
					dl->busy = false;
					dl->file = nullptr;
					dl->btnText = u"O‘rnatish"_q;
					statusLabel->setText(u"Tayyor! O‘rnatuvchi ishga tushirilmoqda..."_q);
					const auto execPath = dl->destPath;
					dl->destPath.clear();
					QProcess::startDetached(execPath, {});
					if (const auto strong = weakBox.get()) {
						strong->closeBox();
					}
				});
		});
		box->addLeftButton(rpl::single(u"Keyinroq"_q), [=] {
			box->closeBox();
		});
	}));
}

} // namespace Updates

} // namespace AeroGram
